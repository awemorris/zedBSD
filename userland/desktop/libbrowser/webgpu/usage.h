/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Who uses what, and for what, in WebGPU: the record of how buffers and
 * textures are used within one scope (a render pass, one dispatch or one
 * copy), and the barriers needed to move from one use to the next.
 *
 * A scope takes uses one by one and refuses two that cannot be together on
 * the same part.  A texture's part is one level of one layer of one aspect;
 * a buffer is one part.  Entering a scope compares each part it uses with
 * how that part was last used, lists the barriers, and remembers the new
 * use.  The barriers and the checks come from the same record, so what
 * passes the check also gets its barriers.
 *
 * The uses are WebGPU's own; turning them into a graphics API's stages,
 * accesses and layouts is left to the caller that records the commands.
 */

#ifndef KEILAND_BROWSER_WEBGPU_USAGE_H
#define KEILAND_BROWSER_WEBGPU_USAGE_H

#include "base/base.h"

#include <stdint.h>

/* How a buffer or a part of a texture is used; the reads first, then the writes. */
#define WEBGPU_USE_NONE			0U
#define WEBGPU_USE_COPY_SRC		(1U << 0)
#define WEBGPU_USE_INDEX		(1U << 1)
#define WEBGPU_USE_VERTEX		(1U << 2)
#define WEBGPU_USE_INDIRECT		(1U << 3)
#define WEBGPU_USE_UNIFORM		(1U << 4)
#define WEBGPU_USE_STORAGE_READ		(1U << 5)
#define WEBGPU_USE_SAMPLED		(1U << 6)
#define WEBGPU_USE_DEPTH_READ		(1U << 7)
#define WEBGPU_USE_COPY_DST		(1U << 8)
#define WEBGPU_USE_STORAGE		(1U << 9)
#define WEBGPU_USE_STORAGE_WRITE	(1U << 10)
#define WEBGPU_USE_STORAGE_BOTH		(1U << 11)
#define WEBGPU_USE_ATTACHMENT		(1U << 12)
#define WEBGPU_USE_READS		0x00ffU
#define WEBGPU_USE_WRITES		0x1f00U

/* A box of a texture's parts.  A buffer has one: { 0, 1, 0, 1, 1 }. */
struct webgpu_range {
	uint32_t base_level, levels;
	uint32_t base_layer, layers;
	uint32_t aspects;		/* bits, as many as the shape has */
};

/* What a resource is made of: a buffer is one level, one layer and one aspect. */
struct webgpu_shape {
	uint32_t levels;
	uint32_t layers;
	uint32_t aspects;		/* how many: 1 or 2 */
	int texture;
};

/* How a resource was last used.  It is part of the resource, and only the thread that submits touches it. */
struct webgpu_track {
	struct webgpu_shape shape;
	uint16_t whole;			/* every part's use, when parts is NULL */
	uint16_t *parts;		/* [aspect][level][layer] */
};

/* Two uses that cannot be together, and where: the level, the layer and the aspect are each a number counted from 0. */
struct webgpu_conflict {
	const void *resource;
	uint32_t level, layer, aspect;
	uint16_t before, added;
};

/* A wait, and for a texture a change of layout, before a scope starts. */
struct webgpu_barrier {
	void *resource;
	struct webgpu_range range;
	uint16_t before, after;
};

/*
 * The uses of one scope, resource by resource, in the order the resources
 * were first added.  It holds no reference to a resource: the caller keeps
 * the resources alive while the scope names them.
 */
struct webgpu_scope;

/* The scope (usage.c): making one, emptying it, and recording uses in it. */
int webgpu_scope_create(struct webgpu_scope **scope);
void webgpu_scope_free(struct webgpu_scope *scope);
void webgpu_scope_clear(struct webgpu_scope *scope);
int webgpu_scope_add(struct webgpu_scope *scope, void *resource, const struct webgpu_shape *shape, const struct webgpu_range *range, uint16_t use, struct webgpu_conflict *conflict);
int webgpu_scope_join(struct webgpu_scope *scope, const struct webgpu_scope *other, struct webgpu_conflict *conflict);
int webgpu_scope_failed(const struct webgpu_scope *scope);
uint32_t webgpu_scope_count(const struct webgpu_scope *scope);
void *webgpu_scope_resource(const struct webgpu_scope *scope, uint32_t index);
uint16_t webgpu_scope_use(const struct webgpu_scope *scope, uint32_t index, uint32_t level, uint32_t layer, uint32_t aspect);

/* A resource's own record of how it was last used (usage.c). */
void webgpu_track_init(struct webgpu_track *track, const struct webgpu_shape *shape);
void webgpu_track_release(struct webgpu_track *track);
uint16_t webgpu_track_use(const struct webgpu_track *track, uint32_t level, uint32_t layer, uint32_t aspect);

/* Finds a resource's track; the caller knows where it is in the resource. */
typedef struct webgpu_track *(*webgpu_track_of)(void *resource);

/* Entering a scope: its barriers, and the new record of each resource it names (usage.c). */
int webgpu_scope_enter(const struct webgpu_scope *scope, webgpu_track_of track_of, struct wb_vector *barriers);

/* The name of a use, for messages (usage.c). */
const char *webgpu_use_name(uint16_t use);

#endif
