/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "webgpu/limits.h"

#include <errno.h>

const struct webgpu_limit_info *
webgpu_limit_info(
	uint32_t index)
{
	(void)index;
	return NULL;
}

void
webgpu_limits_default(
	int compatibility,
	struct webgpu_limits *limits)
{
	(void)compatibility;
	(void)limits;
}

uint64_t
webgpu_limit_get(
	const struct webgpu_limits *limits,
	uint32_t index)
{
	(void)limits;
	(void)index;
	return 0;
}

void
webgpu_limit_set(
	struct webgpu_limits *limits,
	uint32_t index,
	uint64_t value)
{
	(void)limits;
	(void)index;
	(void)value;
}

int
webgpu_limit_request(
	const struct webgpu_limits *adapter,
	const char *name,
	size_t length,
	uint64_t value,
	struct webgpu_limits *limits,
	char *text,
	size_t room)
{
	(void)adapter;
	(void)name;
	(void)length;
	(void)value;
	(void)limits;
	(void)text;
	(void)room;
	return EINVAL;
}
