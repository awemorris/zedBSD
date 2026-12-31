/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bind groups of WebGPU's device layer: createBindGroup by the rules of
 * WebGPU, and what a group uses when it is bound.
 *
 * A group keeps its resources in the order of its layout's entries, which is
 * that of their bindings, with the range of each buffer and the place of its
 * dynamic offset worked out.  It holds its layout and its resources: a
 * buffer, a view (also the one made for a texture given directly) or a
 * sampler.  A resource that is destroyed later stays held, and what binds the
 * group is refused when it is submitted.
 *
 * Only the thread that runs the device timeline touches a group.
 */

#ifndef KEILAND_BROWSER_WEBGPU_GROUP_H
#define KEILAND_BROWSER_WEBGPU_GROUP_H

#include "webgpu/device.h"
#include "webgpu/layout-object.h"
#include "webgpu/object.h"
#include "webgpu/usage.h"

#include <stdint.h>

struct webgpu_view;

/* What a page gave as one entry of a bind group: exactly one resource. */
struct webgpu_binding_value {
	uint32_t binding;
	struct webgpu_object *resource;	/* a buffer, a texture, a view or a sampler */
	uint64_t offset, size;		/* of a buffer; size is UINT64_MAX when left out */
};

/* One binding of a group, at the place of its entry in the layout. */
struct webgpu_bound {
	const struct webgpu_layout_entry *entry;
	struct webgpu_object *resource;	/* held: the buffer, the view or the sampler */
	uint64_t offset, size;		/* of a buffer, with the size worked out */
	uint32_t dynamic;		/* the place of its dynamic offset in the group, or UINT32_MAX */
};

/* A GPUBindGroup. */
struct webgpu_group {
	struct webgpu_object object;
	struct webgpu_group_layout *layout;	/* held; NULL when the group is invalid */
	struct webgpu_bound *bound;		/* count of them, by the layout's entries */
	uint32_t count;
};

/* Making and ending a bind group (group.c). */
void webgpu_group_create(struct webgpu_device *device, struct webgpu_group *group, struct webgpu_group_layout *layout, const struct webgpu_binding_value *values, uint32_t count, const char *label);
void webgpu_group_free(struct webgpu_object *object);

/* What a bound group uses (group-uses.c): the uses it adds to a scope, and what of it can no longer be used. */
int webgpu_group_uses(const struct webgpu_group *group, struct webgpu_scope *scope, struct webgpu_conflict *conflict);
const struct webgpu_object *webgpu_group_unfit(const struct webgpu_group *group);
void webgpu_group_view_range(const struct webgpu_view *view, struct webgpu_range *range);

#endif
