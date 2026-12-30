/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "webgpu/texture.h"

#include <errno.h>

int
webgpu_texture_check(
	const struct webgpu_texture_shape *shape,
	const struct webgpu_limits *limits,
	uint32_t features,
	char *text,
	size_t room)
{
	(void)shape;
	(void)limits;
	(void)features;
	(void)text;
	(void)room;
	return EINVAL;
}

int
webgpu_view_resolve(
	const struct webgpu_texture_shape *texture,
	struct webgpu_view_shape *view,
	uint32_t features,
	char *text,
	size_t room)
{
	(void)texture;
	(void)view;
	(void)features;
	(void)text;
	(void)room;
	return EINVAL;
}

void
webgpu_level_size(
	const struct webgpu_texture_shape *shape,
	uint32_t level,
	int physical,
	struct webgpu_extent *size)
{
	(void)shape;
	(void)level;
	(void)physical;
	(void)size;
}

uint32_t
webgpu_level_most(
	enum webgpu_dimension dimension,
	const struct webgpu_extent *size)
{
	(void)dimension;
	(void)size;
	return 0;
}

int
webgpu_copy_place_check(
	const struct webgpu_texture_shape *shape,
	uint32_t level,
	const struct webgpu_extent *origin,
	const struct webgpu_extent *size,
	char *text,
	size_t room)
{
	(void)shape;
	(void)level;
	(void)origin;
	(void)size;
	(void)text;
	(void)room;
	return EINVAL;
}

int
webgpu_copy_layout_check(
	const struct webgpu_layout *layout,
	uint32_t block_width,
	uint32_t block_height,
	uint32_t block_bytes,
	const struct webgpu_extent *size,
	uint64_t available,
	int aligned,
	uint64_t *needed,
	char *text,
	size_t room)
{
	(void)layout;
	(void)block_width;
	(void)block_height;
	(void)block_bytes;
	(void)size;
	(void)available;
	(void)aligned;
	(void)needed;
	(void)text;
	(void)room;
	return EINVAL;
}
