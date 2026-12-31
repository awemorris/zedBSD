/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure ZBL6 version, size, and flag classification shared with host fixtures.
 */

#ifndef KERN_HAL_AMD64_PCAT_HANDOFF_VALIDATION_H
#define KERN_HAL_AMD64_PCAT_HANDOFF_VALIDATION_H

#include <stdint.h>
#include "bootloader/include/amd64-handoff.h"

/* Any home the loaders may choose for the image (amd64-kernel-image.h). */
int zbl6_kernel_placement_valid(uint64_t kernel_phys_start, uint64_t kernel_phys_end);

/* Validates pointed-to copies after the envelope's low-address bounds check. */
int zbl6_memory_envelope_valid(const struct zbl6_memory_handoff *memory, uint32_t source);
int zbl6_memory_contents_valid(const struct zbl6_memory_handoff *memory,
    const struct zbl6_memory_range_v6 *ranges,
    const struct zbl6_boot_allocation *allocations);

enum zbl6_handoff_form {
	ZBL6_HANDOFF_FORM_INVALID = 0,
	ZBL6_HANDOFF_FORM_LEGACY_BIOS,
	ZBL6_HANDOFF_FORM_LEGACY_UEFI,
	ZBL6_HANDOFF_FORM_V5_BIOS,
	ZBL6_HANDOFF_FORM_V5_UEFI,
	ZBL6_HANDOFF_FORM_V6_BIOS,
	ZBL6_HANDOFF_FORM_V6_UEFI,
	ZBL6_HANDOFF_FORM_V7_UEFI,
	ZBL6_HANDOFF_FORM_V8_UEFI
};

/*
 * Validates the runtime part of a version-eight handoff: where its copy of
 * the runtime descriptors lies, before the HAL copies it, and then the
 * copied descriptors themselves.
 */
int zbl6_uefi_runtime_envelope_valid(const struct zbl6_uefi_runtime_handoff *runtime, const struct zbl6_memory_handoff *memory, const struct zbl6_boot_allocation *allocations);
int zbl6_uefi_runtime_descriptors_valid(const struct zbl6_uefi_runtime_handoff *runtime, const uint8_t *descriptors);

enum zbl6_handoff_form
zbl6_handoff_classify(
	uint16_t version,
	uint16_t size,
	uint32_t flags);

enum zbl6_handoff_form
zbl6_handoff_classify_raw(
	const void *raw_handoff);

/* Whether a UEFI handoff carries a framebuffer. */
enum zbl6_framebuffer_handoff {
	/* The handoff carries no framebuffer. */
	ZBL6_FRAMEBUFFER_HANDOFF_NONE = 0,
	/* The handoff carries a framebuffer the HAL must check. */
	ZBL6_FRAMEBUFFER_HANDOFF_PRESENT,
	/* The version always carries one, but the flag is clear. */
	ZBL6_FRAMEBUFFER_HANDOFF_MISSING
};

/* What the check of a handed-over framebuffer found. */
enum zbl6_framebuffer_geometry {
	/* The HAL can map and draw the framebuffer. */
	ZBL6_FRAMEBUFFER_GEOMETRY_VALID = 0,
	/* The picture, its rows or its pixel layout are invalid. */
	ZBL6_FRAMEBUFFER_GEOMETRY_INVALID,
	/* The picture does not fit the extent, or the extent the window. */
	ZBL6_FRAMEBUFFER_EXTENT_INVALID
};

enum zbl6_framebuffer_handoff
zbl6_uefi_framebuffer_handoff(
	uint16_t version,
	uint32_t flags);

enum zbl6_framebuffer_geometry
zbl6_framebuffer_geometry_check(
	uint64_t base,
	uint64_t size,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	uint32_t format);

int
zbl6_uefi_partition_handoff_valid(
	uint16_t version,
	uint8_t scheme,
	uint8_t root_partition_index,
	uint8_t loader_partition_index,
	uint32_t flags);

/* The grid of characters the early console draws on the framebuffer, as the text screen record names it. */
struct zbl6_text_grid {
	uint32_t scale;
	uint32_t columns;
	uint32_t rows;
	uint32_t left;
	uint32_t top;
};

/*
 * Finds where the loader's text screen record lies in the bootstrap block of
 * a UEFI boot; 0 when the boot has no block that holds it whole.
 */
int
zbl6_text_screen_address(
	const struct zbl6_memory_handoff *memory,
	const struct zbl6_boot_allocation *allocations,
	uint64_t *address);

/*
 * Whether a copy of the text screen record can be taken as it is: a whole
 * record of this version whose framebuffer and grid are the early console's,
 * with a cursor and characters inside them.
 */
int
zbl6_text_screen_valid(
	const struct zbl6_text_screen *screen,
	const struct zbl6_framebuffer *framebuffer,
	const struct zbl6_text_grid *grid);

#endif
