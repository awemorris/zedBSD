/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 extended processor state: enabling it on every CPU and the save
 * areas that hold a context's registers.
 */

#include "asm.h"
#include "defs.h"
#include <hal/hal.h>
#include "xstate.h"

/* Nonzero builds the extended state; zero keeps every CPU in FXSAVE mode. */
#define XSTATE_ENABLED 0

/* The layout reported until the boot CPU has decided one. */
static const struct amd64_xstate_layout fxsave_layout = {
	.mode = AMD64_XSTATE_MODE_FXSAVE,
	.size = AMD64_XSTATE_LEGACY_SIZE,
	.alloc_size = AMD64_XSTATE_LEGACY_SIZE
};

/* The area every new context starts from. */
static uint8_t initial_image[AMD64_XSTATE_AREA_MAX]
	__attribute__((aligned(AMD64_XSTATE_ALIGNMENT)));

int
amd64_xstate_cpu_select(
	int boot_cpu)
{
	UNUSED_PARAMETER(boot_cpu);
	return 0;
}

int
amd64_xstate_cpu_enable(
	int boot_cpu)
{
	UNUSED_PARAMETER(boot_cpu);
	return -1;
}

void
amd64_xstate_boot_finish(void)
{
}

void
amd64_xstate_report(void)
{
}

const struct amd64_xstate_layout *
amd64_xstate_get_layout(void)
{
	return &fxsave_layout;
}

uint32_t
amd64_xstate_mxcsr_mask(void)
{
	return AMD64_MXCSR_MASK_DEFAULT;
}

const void *
amd64_xstate_initial_image(void)
{
	return initial_image;
}

void *
amd64_xstate_area_alloc(
	unsigned count,
	void **raw)
{
	UNUSED_PARAMETER(count);
	*raw = NULL;
	return NULL;
}

void
amd64_xstate_area_free(
	void *raw)
{
	UNUSED_PARAMETER(raw);
}

void *
amd64_xstate_area_at(
	void *areas,
	unsigned index)
{
	UNUSED_PARAMETER(index);
	return areas;
}

void
amd64_xstate_save(
	void *area)
{
	UNUSED_PARAMETER(area);
}

void
amd64_xstate_save_switch(
	void *area)
{
	UNUSED_PARAMETER(area);
}

void
amd64_xstate_restore(
	const void *area)
{
	UNUSED_PARAMETER(area);
}

void
amd64_xstate_copy(
	void *destination,
	const void *source)
{
	UNUSED_PARAMETER(destination);
	UNUSED_PARAMETER(source);
}
