/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "webgpu/format.h"

#include <errno.h>

enum webgpu_format
webgpu_format_find(
	const char *name,
	size_t length)
{
	(void)name;
	(void)length;
	return WEBGPU_FORMAT_NONE;
}

const struct webgpu_format_info *
webgpu_format_info(
	enum webgpu_format format)
{
	(void)format;
	return NULL;
}

int
webgpu_format_allowed(
	enum webgpu_format format,
	uint32_t features)
{
	(void)format;
	(void)features;
	return 0;
}

uint32_t
webgpu_format_abilities(
	enum webgpu_format format,
	uint32_t features)
{
	(void)format;
	(void)features;
	return 0;
}

enum webgpu_sample_type
webgpu_format_sample(
	enum webgpu_format format,
	uint32_t aspect,
	uint32_t features)
{
	(void)format;
	(void)aspect;
	(void)features;
	return WEBGPU_SAMPLE_NONE;
}

int
webgpu_format_views(
	enum webgpu_format texture,
	enum webgpu_format view)
{
	(void)texture;
	(void)view;
	return 0;
}
