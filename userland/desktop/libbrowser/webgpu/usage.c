/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record of how WebGPU's buffers and textures are used, the check of
 * the uses that cannot be together, and the barriers between scopes.
 */

#include "webgpu/usage.h"

#include <errno.h>

/*
 * Makes an empty scope.
 */
int
webgpu_scope_create(
	struct webgpu_scope **scope)
{
	/* Nothing is made yet. */
	*scope = NULL;
	return ENOMEM;
}

/*
 * Frees a scope and what it recorded.
 */
void
webgpu_scope_free(
	struct webgpu_scope *scope)
{
	UNUSED_PARAMETER(scope);
}

/*
 * Empties a scope and keeps its storage for the next one.
 */
void
webgpu_scope_clear(
	struct webgpu_scope *scope)
{
	UNUSED_PARAMETER(scope);
}

/*
 * Records one use of a box of a resource's parts in a scope.
 */
int
webgpu_scope_add(
	struct webgpu_scope *scope,
	void *resource,
	const struct webgpu_shape *shape,
	const struct webgpu_range *range,
	uint16_t use,
	struct webgpu_conflict *conflict)
{
	UNUSED_PARAMETER(scope);
	UNUSED_PARAMETER(resource);
	UNUSED_PARAMETER(shape);
	UNUSED_PARAMETER(range);
	UNUSED_PARAMETER(use);
	UNUSED_PARAMETER(conflict);

	/* Nothing is recorded yet. */
	return ENOMEM;
}

/*
 * Reports whether a use was refused since the scope was last emptied.
 */
int
webgpu_scope_failed(
	const struct webgpu_scope *scope)
{
	UNUSED_PARAMETER(scope);

	/* Nothing is recorded yet. */
	return 0;
}

/*
 * Reports how many resources the scope names.
 */
uint32_t
webgpu_scope_count(
	const struct webgpu_scope *scope)
{
	UNUSED_PARAMETER(scope);

	/* Nothing is recorded yet. */
	return 0;
}

/*
 * Reports the resource at a number below the count.
 */
void *
webgpu_scope_resource(
	const struct webgpu_scope *scope,
	uint32_t index)
{
	UNUSED_PARAMETER(scope);
	UNUSED_PARAMETER(index);

	/* Nothing is recorded yet. */
	return NULL;
}

/*
 * Starts the record of a resource that has not been used.
 */
void
webgpu_track_init(
	struct webgpu_track *track,
	const struct webgpu_shape *shape)
{
	/* Every part is unused. */
	track->shape = *shape;
	track->whole = WEBGPU_USE_NONE;
	track->parts = NULL;
}

/*
 * Frees what a resource's record holds.
 */
void
webgpu_track_release(
	struct webgpu_track *track)
{
	UNUSED_PARAMETER(track);
}

/*
 * Lists the barriers a scope needs and records its uses.
 */
int
webgpu_scope_enter(
	const struct webgpu_scope *scope,
	webgpu_track_of track_of,
	struct wb_vector *barriers)
{
	UNUSED_PARAMETER(scope);
	UNUSED_PARAMETER(track_of);
	UNUSED_PARAMETER(barriers);

	/* Nothing is computed yet. */
	return ENOMEM;
}

/*
 * Names a use.
 */
const char *
webgpu_use_name(
	uint16_t use)
{
	UNUSED_PARAMETER(use);

	/* Nothing is named yet. */
	return "none";
}
