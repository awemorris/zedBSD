/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a bound group uses: the uses it adds to a usage scope, and whether all
 * of it can still be used when the work is submitted.
 *
 * Every binding counts, whatever its visibility, as WebGPU's usage scopes
 * have it.  A buffer is one part.  A texture's parts are the levels and
 * layers its view sees, of the aspects it reads; where a format has both,
 * aspect 0 of the texture's record is depth and aspect 1 stencil.
 */

#include "webgpu/group.h"

#include "webgpu/buffer.h"
#include "webgpu/sampler.h"
#include "webgpu/texture-object.h"

#include <assert.h>
#include <string.h>

static uint16_t webgpu_group_use(const struct webgpu_layout_entry *entry);
static void webgpu_group_view_range(const struct webgpu_view *view, struct webgpu_range *range);

/*
 * Adds the uses of a group's resources to a scope: 0, or the error of the
 * scope, with the two uses that cannot be together in conflict.  A sampler
 * uses no memory of its own.
 */
int
webgpu_group_uses(
	const struct webgpu_group *group,
	struct webgpu_scope *scope,
	struct webgpu_conflict *conflict)
{
	const struct webgpu_bound *bound;
	struct webgpu_buffer *buffer;
	struct webgpu_view *view;
	struct webgpu_range range;
	uint32_t place;
	uint16_t use;
	int error;

	/* Each binding in turn. */
	for (place = 0; place < group->count; place++) {
		bound = &group->bound[place];
		if (bound->entry->kind == WEBGPU_BINDING_SAMPLER)
			continue;

		use = webgpu_group_use(bound->entry);

		/* A buffer is one part; a texture is used where its view looks. */
		if (bound->resource->kind == WEBGPU_KIND_BUFFER) {
			buffer = (struct webgpu_buffer *)bound->resource;
			memset(&range, 0, sizeof(range));
			range.levels = 1;
			range.layers = 1;
			range.aspects = 1;
			error = webgpu_scope_add(scope, buffer, &buffer->track.shape, &range, use, conflict);
		} else {
			view = (struct webgpu_view *)bound->resource;
			webgpu_group_view_range(view, &range);
			error = webgpu_scope_add(scope, view->texture, &view->texture->track.shape, &range, use, conflict);
		}
		if (error != 0)
			return error;
	}

	/* Succeeded: the scope holds every use. */
	return 0;
}

/*
 * Finds the first resource of a group that can no longer be used: a buffer
 * that is destroyed or mapped, or a destroyed texture; NULL when all can.
 */
const struct webgpu_object *
webgpu_group_unfit(
	const struct webgpu_group *group)
{
	const struct webgpu_object *resource;
	const struct webgpu_buffer *buffer;
	const struct webgpu_view *view;
	uint32_t place;
	int usable;

	/* Each resource that has a state. */
	for (place = 0; place < group->count; place++) {
		resource = group->bound[place].resource;
		if (resource->kind == WEBGPU_KIND_BUFFER) {
			buffer = (const struct webgpu_buffer *)resource;
			usable = webgpu_buffer_free_to_use(buffer);
			if (usable == 0)
				return resource;
		} else if (resource->kind == WEBGPU_KIND_VIEW) {
			view = (const struct webgpu_view *)resource;
			if (view->texture->object.destroyed != 0)
				return &view->texture->object;
		}
	}

	/* Succeeded: every resource can be used. */
	return NULL;
}

/* The use a shader makes of a binding that is not a sampler. */
static uint16_t
webgpu_group_use(
	const struct webgpu_layout_entry *entry)
{
	switch (entry->kind) {
	case WEBGPU_BINDING_UNIFORM:
		return WEBGPU_USE_UNIFORM;
	case WEBGPU_BINDING_STORAGE:
		return WEBGPU_USE_STORAGE;
	case WEBGPU_BINDING_STORAGE_READ:
		return WEBGPU_USE_STORAGE_READ;
	case WEBGPU_BINDING_STORAGE_TEXTURE:
		if (entry->access == WEBGPU_ACCESS_WRITE_ONLY)
			return WEBGPU_USE_STORAGE_WRITE;
		if (entry->access == WEBGPU_ACCESS_READ_ONLY)
			return WEBGPU_USE_STORAGE_READ;
		return WEBGPU_USE_STORAGE_BOTH;
	default:
		break;
	}

	/* Textures and external textures are sampled. */
	return WEBGPU_USE_SAMPLED;
}

/* The parts of its texture a view sees; a 3d view's one layer is the whole depth. */
static void
webgpu_group_view_range(
	const struct webgpu_view *view,
	struct webgpu_range *range)
{
	const struct webgpu_texture *texture;

	texture = view->texture;

	memset(range, 0, sizeof(*range));
	range->base_level = view->shape.base_level;
	range->levels = view->shape.levels;
	range->base_layer = view->shape.base_layer;
	range->layers = view->shape.layers;
	if (texture->shape.dimension == WEBGPU_DIMENSION_3D) {
		range->base_layer = 0;
		range->layers = 1;
	}

	/* A record of one aspect has that one; one of two has depth first, then stencil. */
	range->aspects = 1;
	if (texture->track.shape.aspects == 2U) {
		range->aspects = 3;
		if (view->shape.aspect == WEBGPU_ASPECT_DEPTH_ONLY)
			range->aspects = 1;
		if (view->shape.aspect == WEBGPU_ASPECT_STENCIL_ONLY)
			range->aspects = 2;
	}
}
