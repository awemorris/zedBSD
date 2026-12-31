/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The textures of WebGPU's device timeline and their views: createTexture and
 * destroy, createView, and the view a texture stands for where a view is
 * asked.
 */

#include "webgpu/texture-object.h"

#include "webgpu/backend.h"
#include "webgpu/session.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int webgpu_texture_binding_check(const struct webgpu_texture_descriptor *descriptor, uint32_t features, char *text, size_t room);
static enum webgpu_view_dimension webgpu_texture_bound_as(const struct webgpu_texture_descriptor *descriptor, uint32_t features);
static int webgpu_texture_keep(struct webgpu_texture *texture, const struct webgpu_texture_shape *shape);
static void webgpu_texture_report(struct webgpu_device *device, const struct webgpu_object *object, const char *refusal);

/*
 * Makes the texture of a handle the page made.
 *
 * A texture that fails a check or has no memory is invalid, and an error of
 * the device says why.
 */
void
webgpu_texture_create(
	struct webgpu_device *device,
	struct webgpu_texture *texture,
	const struct webgpu_texture_descriptor *descriptor)
{
	struct webgpu_session *session;
	char text[WEBGPU_ERROR_ROOM];
	const char *why;
	int error;

	assert(texture->object.kind == WEBGPU_KIND_TEXTURE);

	/* The texture holds its device and has its number, even when it is refused. */
	webgpu_object_begin(&texture->object, device, descriptor->label);

	/* What the page's side knows of it; the list of view formats is copied only once it has passed. */
	texture->shape = descriptor->shape;
	texture->shape.view_formats = NULL;
	texture->shape.view_format_count = 0;

	/* A lost device makes only invalid objects, and raises nothing. */
	if (device->lost != 0) {
		texture->object.invalid = 1;
		return;
	}

	/* The rules of createTexture, then those a compatibility device adds. */
	error = webgpu_texture_check(&descriptor->shape, &device->limits, device->features, text, sizeof(text));
	if (error == 0)
		error = webgpu_texture_binding_check(descriptor, device->features, text, sizeof(text));
	if (error != 0) {
		texture->object.invalid = 1;
		webgpu_texture_report(device, &texture->object, text);
		return;
	}

	/* What the texture keeps of its own: the formats it may be viewed in and the records of its parts. */
	texture->bound_as = webgpu_texture_bound_as(descriptor, device->features);
	error = webgpu_texture_keep(texture, &descriptor->shape);
	if (error != 0) {
		texture->object.invalid = 1;
		webgpu_report(device, WEBGPU_ERROR_MEMORY, "out of memory");
		return;
	}

	/* The memory on the GPU, filled with zeros. */
	session = device->session;
	why = "the texture cannot be made";
	error = session->backend->make(session->native, &texture->object, &why);
	if (error != 0) {
		texture->object.invalid = 1;
		webgpu_report_failure(device, error, why);
	}
}

/*
 * Destroys a texture: its GPU memory goes and it can never be used again.  It
 * may be called any number of times.
 */
void
webgpu_texture_destroy(
	struct webgpu_texture *texture)
{
	struct webgpu_session *session;

	/* The texture is over; a submit that uses it is refused from now on. */
	session = texture->object.device->session;
	texture->object.destroyed = 1;

	/* Frees what the backend made for it; a second call finds nothing. */
	session->backend->release(session->native, &texture->object);
}

/*
 * Releases what a texture owns at its last hold.
 */
void
webgpu_texture_free(
	struct webgpu_object *object)
{
	struct webgpu_texture *texture;

	/* The object is the first member of its texture. */
	texture = (struct webgpu_texture *)object;

	/* The records of its parts, and its copy of the view formats; a handle never set up has none. */
	webgpu_track_release(&texture->track);
	free(texture->cleared);
	free((void *)texture->shape.view_formats);
}

/*
 * Makes the view of a handle the page made, of a texture.
 *
 * A destroyed texture can still be viewed, though the backend has nothing to
 * view any more; an invalid texture gives an invalid view and an error.
 */
void
webgpu_view_create(
	struct webgpu_texture *texture,
	struct webgpu_view *view,
	const struct webgpu_view_descriptor *descriptor)
{
	struct webgpu_device *device;
	struct webgpu_session *session;
	struct webgpu_view_shape resolved;
	char text[WEBGPU_ERROR_ROOM];
	const char *why;
	int usable;
	int error;

	assert(view->object.kind == WEBGPU_KIND_VIEW);

	/* A view belongs to the texture's device and keeps the texture, even when it is refused. */
	device = texture->object.device;
	webgpu_object_begin(&view->object, device, descriptor->label);
	webgpu_object_hold(&texture->object);
	view->texture = texture;
	view->shape = descriptor->shape;

	/* A lost device makes only invalid objects, and raises nothing. */
	if (device->lost != 0) {
		view->object.invalid = 1;
		return;
	}

	/* The texture must be valid to be viewed. */
	usable = webgpu_object_usable(&texture->object, device);
	if (usable == 0) {
		view->object.invalid = 1;
		webgpu_texture_report(device, &view->object, "the texture is invalid");
		return;
	}

	/* No feature that would let channels be rearranged is offered. */
	if (descriptor->swizzled != 0) {
		view->object.invalid = 1;
		webgpu_texture_report(device, &view->object, "swizzle needs the texture-component-swizzle feature");
		return;
	}

	/* Puts in the defaults and checks the view against the texture. */
	resolved = descriptor->shape;
	error = webgpu_view_resolve(&texture->shape, &resolved, device->features, text, sizeof(text));
	if (error != 0) {
		view->object.invalid = 1;
		webgpu_texture_report(device, &view->object, text);
		return;
	}

	/* The view keeps the shape with no default left. */
	view->shape = resolved;

	/* A view that can be drawn into remembers the size of its level. */
	if ((resolved.usage & WEBGPU_TEXTURE_RENDER_ATTACHMENT) != 0) {
		webgpu_level_size(&texture->shape, resolved.base_level, 0, &view->render);
		view->render.layers = 1;
	}

	/* A destroyed texture has no memory left to make a view of. */
	if (texture->object.destroyed != 0)
		return;

	/* What the GPU needs to read the view. */
	session = device->session;
	why = "the view cannot be made";
	error = session->backend->make(session->native, &view->object, &why);
	if (error != 0) {
		view->object.invalid = 1;
		webgpu_report_failure(device, error, why);
	}
}

/*
 * Makes the view a texture stands for where a view is asked: the one a
 * createView with no descriptor would make.  The caller has its one hold;
 * NULL without memory, which the caller reports.
 */
struct webgpu_view *
webgpu_texture_view(
	struct webgpu_texture *texture)
{
	struct webgpu_view_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_view *view;

	/* A view like any other, with its own handle. */
	object = webgpu_object_make(WEBGPU_KIND_VIEW);
	if (object == NULL)
		return NULL;

	/* Every member left out. */
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.levels = WEBGPU_WHOLE;
	descriptor.shape.layers = WEBGPU_WHOLE;

	/* Makes it as createView does. */
	view = (struct webgpu_view *)object;
	webgpu_view_create(texture, view, &descriptor);

	/* Succeeded: the view, which is invalid if the texture cannot be viewed so. */
	return view;
}

/*
 * Releases what a view holds at its last hold.
 */
void
webgpu_view_free(
	struct webgpu_object *object)
{
	struct webgpu_view *view;

	/* The object is the first member of its view. */
	view = (struct webgpu_view *)object;

	/* A handle never set up views nothing. */
	if (view->texture != NULL)
		webgpu_object_release(&view->texture->object);
}

/* Checks what textureBindingViewDimension asks of a compatibility device; a core device ignores it. */
static int
webgpu_texture_binding_check(
	const struct webgpu_texture_descriptor *descriptor,
	uint32_t features,
	char *text,
	size_t room)
{
	/* A core device binds a texture in any dimension that suits it. */
	if ((features & WEBGPU_FEATURE_CORE) != 0)
		return 0;

	/* One layer for 2d, six for a cube. */
	if (descriptor->bound_as == WEBGPU_VIEW_2D && descriptor->shape.size.layers != 1) {
		snprintf(text, room, "textureBindingViewDimension 2d needs one layer, not %u", descriptor->shape.size.layers);
		return EINVAL;
	}

	if (descriptor->bound_as == WEBGPU_VIEW_CUBE && descriptor->shape.size.layers != 6) {
		snprintf(text, room, "textureBindingViewDimension cube needs 6 layers, not %u", descriptor->shape.size.layers);
		return EINVAL;
	}

	/* There are no arrays of cubes. */
	if (descriptor->bound_as == WEBGPU_VIEW_CUBE_ARRAY) {
		snprintf(text, room, "textureBindingViewDimension cube-array needs the core feature");
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Reports the only dimension a compatibility device binds a texture as; DEFAULT for a core one. */
static enum webgpu_view_dimension
webgpu_texture_bound_as(
	const struct webgpu_texture_descriptor *descriptor,
	uint32_t features)
{
	/* A core device has no such restriction. */
	if ((features & WEBGPU_FEATURE_CORE) != 0)
		return WEBGPU_VIEW_DEFAULT;

	/* The page's choice. */
	if (descriptor->bound_as != WEBGPU_VIEW_DEFAULT)
		return descriptor->bound_as;

	/* Else the one the texture's dimension gives. */
	if (descriptor->shape.dimension == WEBGPU_DIMENSION_1D)
		return WEBGPU_VIEW_1D;
	if (descriptor->shape.dimension == WEBGPU_DIMENSION_3D)
		return WEBGPU_VIEW_3D;
	if (descriptor->shape.size.layers != 1)
		return WEBGPU_VIEW_2D_ARRAY;

	/* A single 2d image. */
	return WEBGPU_VIEW_2D;
}

/* Gives a texture that passed the checks its copy of the view formats and the records of its parts; 0 or ENOMEM. */
static int
webgpu_texture_keep(
	struct webgpu_texture *texture,
	const struct webgpu_texture_shape *shape)
{
	const struct webgpu_format_info *info;
	struct webgpu_shape parts;
	enum webgpu_format *formats;
	size_t bits;

	/* A copy of the view formats, which the caller's list does not outlive. */
	if (shape->view_format_count != 0) {
		formats = calloc(shape->view_format_count, sizeof(*formats));
		if (formats == NULL)
			return ENOMEM;

		memcpy(formats, shape->view_formats, (size_t)shape->view_format_count * sizeof(*formats));
		texture->shape.view_formats = formats;
		texture->shape.view_format_count = shape->view_format_count;
	}

	/* A part is a level of a layer of an aspect; only a 2d texture has layers. */
	memset(&parts, 0, sizeof(parts));
	parts.levels = shape->levels;
	parts.layers = 1;
	if (shape->dimension == WEBGPU_DIMENSION_2D)
		parts.layers = shape->size.layers;
	parts.aspects = 1;
	info = webgpu_format_info(shape->format);
	if ((info->aspects & WEBGPU_ASPECT_DEPTH) != 0 && (info->aspects & WEBGPU_ASPECT_STENCIL) != 0)
		parts.aspects = 2;
	parts.texture = 1;
	webgpu_track_init(&texture->track, &parts);

	/* Nothing has been written yet; the counts passed the checks, so the product is small. */
	bits = (size_t)parts.levels * parts.layers;
	texture->cleared = calloc((bits + 7U) / 8U, 1);
	if (texture->cleared == NULL)
		return ENOMEM;

	/* Succeeded: the texture has its records. */
	return 0;
}

/* Raises a validation error that names a texture or a view. */
static void
webgpu_texture_report(
	struct webgpu_device *device,
	const struct webgpu_object *object,
	const char *refusal)
{
	char name[WEBGPU_NAME_ROOM];

	/* The name, then what was wrong. */
	webgpu_object_name(object, name, sizeof(name));
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s: %s", name, refusal);
}
