/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure policy that decides the amd64 extended-state layout every CPU runs
 * with.
 */

#include "xstate-policy.h"

int
amd64_xstate_choose(
	const struct amd64_xstate_cpuid *cpuid,
	int allow_avx512,
	struct amd64_xstate_layout *layout)
{
	(void)cpuid;
	(void)allow_avx512;
	(void)layout;
	return -1;
}

void
amd64_xstate_fxsave_layout(
	struct amd64_xstate_layout *layout,
	uint32_t dropped)
{
	(void)layout;
	(void)dropped;
}

int
amd64_xstate_compatible(
	const struct amd64_xstate_layout *boot,
	const struct amd64_xstate_cpuid *cpuid)
{
	(void)boot;
	(void)cpuid;
	return 0;
}

void
amd64_xstate_init_image(
	const struct amd64_xstate_layout *layout,
	uint8_t *area)
{
	(void)layout;
	(void)area;
}

int
amd64_xstate_header_valid(
	const struct amd64_xstate_layout *layout,
	const uint8_t *area)
{
	(void)layout;
	(void)area;
	return 0;
}

void
amd64_xstate_materialize_legacy(
	const struct amd64_xstate_layout *layout,
	uint8_t *area)
{
	(void)layout;
	(void)area;
}

const char *
amd64_xstate_mode_name(
	enum amd64_xstate_mode mode)
{
	(void)mode;
	return "unknown";
}
