/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure ZBL6 handoff version, size, and flag classification.
 */

#include <stddef.h>

#include "handoff-validation.h"
#include "bootloader/include/amd64-handoff.h"
#include "bootloader/include/amd64-kernel-image.h"

#define ZBL6_BOOTSTRAP_LIMIT (1ULL << 30)
#define ZBL6_PAGE_SIZE 4096U

static int low_array_valid(uint64_t base, uint32_t count, uint32_t stride);
static int allocation_covers(const struct zbl6_memory_handoff *memory,
    const struct zbl6_boot_allocation *allocations, uint64_t base,
    uint64_t size, uint32_t owner);

/*
 * A loader may place the image at its linked address or at any 2 MiB-aligned
 * address inside the bootstrap window; the image itself is bounded by the W^X
 * window.  The exact size is checked against the linked image by the HAL.
 */
int
zbl6_kernel_placement_valid(uint64_t kernel_phys_start, uint64_t kernel_phys_end)
{
	return kernel_phys_start >= AMD64_KERNEL_LINK_PHYS_START &&
	    (kernel_phys_start & (AMD64_KERNEL_PHYS_ALIGN - 1U)) == 0 &&
	    kernel_phys_end > kernel_phys_start &&
	    kernel_phys_end - kernel_phys_start <= AMD64_KERNEL_MAX_BYTES &&
	    kernel_phys_end <= AMD64_KERNEL_PHYS_LIMIT;
}

/* Bounds pointers before the consumer dereferences firmware-owned arrays. */
int
zbl6_memory_envelope_valid(const struct zbl6_memory_handoff *memory, uint32_t source)
{
	if (memory == NULL ||
	    (source != ZBL6_MEMORY_SOURCE_BIOS_E820 && source != ZBL6_MEMORY_SOURCE_UEFI) ||
	    memory->source != source || memory->flags != ZBL6_MEMORY_MAP_COMPLETE ||
	    memory->range_count == 0 || memory->range_count > ZBL6_MAX_MEMORY_RANGES ||
	    memory->range_entry_size != ZBL6_MEMORY_RANGE_V6_SIZE ||
	    memory->allocation_count == 0 || memory->allocation_count > ZBL6_MAX_BOOT_ALLOCATIONS ||
	    memory->allocation_entry_size != ZBL6_BOOT_ALLOCATION_SIZE)
		return 0;
	if (!low_array_valid(memory->ranges, memory->range_count, memory->range_entry_size) ||
	    !low_array_valid(memory->allocations, memory->allocation_count, memory->allocation_entry_size))
		return 0;
	if (memory->bootstrap_cr3 == 0 || memory->bootstrap_cr3 >= ZBL6_BOOTSTRAP_LIMIT ||
	    (memory->bootstrap_cr3 & (ZBL6_PAGE_SIZE - 1U)) != 0 ||
	    !zbl6_kernel_placement_valid(memory->kernel_phys_start, memory->kernel_phys_end))
		return 0;
	return 1;
}

/* The bootstrap still maps one GiB; high RAM descriptors are values only. */
static int
low_array_valid(uint64_t base, uint32_t count, uint32_t stride)
{
	return base != 0 && (base & 7U) == 0 && base < ZBL6_BOOTSTRAP_LIMIT &&
	    (uint64_t)count * stride <= ZBL6_BOOTSTRAP_LIMIT - base;
}

/* Validates immutable copies without following physical pointers on the host. */
int
zbl6_memory_contents_valid(const struct zbl6_memory_handoff *memory,
    const struct zbl6_memory_range_v6 *ranges,
    const struct zbl6_boot_allocation *allocations)
{
	const struct zbl6_memory_range_v6 *range;
	const struct zbl6_boot_allocation *allocation;
	uint64_t previous_end;
	uint32_t i;

	if (memory == NULL || ranges == NULL || allocations == NULL ||
	    !zbl6_memory_envelope_valid(memory, memory->source))
		return 0;
	previous_end = 0;
	for (i = 0; i < memory->range_count; i++) {
		range = &ranges[i];
		if (range->size == 0 || range->size > UINT64_MAX - range->base ||
		    ((range->base | range->size) & (ZBL6_PAGE_SIZE - 1U)) != 0 ||
		    range->base < previous_end || range->type < ZBL6_MEMORY_USABLE ||
		    range->type > ZBL6_MEMORY_BOOT_RECLAIM ||
		    (range->flags & ~ZBL6_RANGE_MIXED_ATTRIBUTES) != 0 ||
		    (range->flags != 0 && (range->type != ZBL6_MEMORY_RESERVED || range->attributes != 0)))
			return 0;
		previous_end = range->base + range->size;
	}
	for (i = 0; i < memory->allocation_count; i++) {
		allocation = &allocations[i];
		if (allocation->size == 0 || allocation->size > UINT64_MAX - allocation->base ||
		    ((allocation->base | allocation->size) & (ZBL6_PAGE_SIZE - 1U)) != 0 ||
		    allocation->owner < ZBL6_BOOT_OWNER_KERNEL || allocation->owner > ZBL6_BOOT_OWNER_STACK ||
		    allocation->lifetime < ZBL6_BOOT_KEEP || allocation->lifetime > ZBL6_BOOT_AFTER_INIT ||
		    (allocation->owner == ZBL6_BOOT_OWNER_KERNEL && allocation->lifetime != ZBL6_BOOT_KEEP) ||
		    (allocation->owner == ZBL6_BOOT_OWNER_BOOTSTRAP && allocation->lifetime == ZBL6_BOOT_AFTER_HANDOFF))
			return 0;
	}
	return allocation_covers(memory, allocations, memory->kernel_phys_start,
	    memory->kernel_phys_end - memory->kernel_phys_start, ZBL6_BOOT_OWNER_KERNEL) &&
	    allocation_covers(memory, allocations, memory->bootstrap_cr3, ZBL6_PAGE_SIZE, ZBL6_BOOT_OWNER_BOOTSTRAP) &&
	    allocation_covers(memory, allocations, memory->ranges,
	    (uint64_t)memory->range_count * memory->range_entry_size, 0) &&
	    allocation_covers(memory, allocations, memory->allocations,
	    (uint64_t)memory->allocation_count * memory->allocation_entry_size, 0);
}

/* One reservation must cover each bootstrap object for its entire lifetime. */
static int
allocation_covers(const struct zbl6_memory_handoff *memory,
    const struct zbl6_boot_allocation *allocations, uint64_t base,
    uint64_t size, uint32_t owner)
{
	const struct zbl6_boot_allocation *allocation;
	uint32_t i;

	for (i = 0; i < memory->allocation_count; i++) {
		allocation = &allocations[i];
		if ((owner == 0 || allocation->owner == owner) &&
		    allocation->base <= base && base - allocation->base < allocation->size &&
		    size <= allocation->size - (base - allocation->base))
			return 1;
	}
	return 0;
}

/*
 * Validates where a version-eight handoff keeps its runtime descriptors.
 *
 * The copy must lie in the low block the bootstrap maps, be covered by one
 * of the loader's boot allocations, and hold whole descriptors of a size
 * the HAL's own copy can take.
 */
int
zbl6_uefi_runtime_envelope_valid(
	const struct zbl6_uefi_runtime_handoff *runtime,
	const struct zbl6_memory_handoff *memory,
	const struct zbl6_boot_allocation *allocations)
{
	uint64_t bytes;
	int placed;
	int covered;

	/* Refuses a missing record. */
	if (runtime == NULL || memory == NULL || allocations == NULL)
		return 0;

	/* Refuses a record without a system table or whose status says the services stayed. */
	if (runtime->system_table == 0 || runtime->status != 0)
		return 0;

	/* Refuses a descriptor too small for its fields, unaligned, or a count of none. */
	if (runtime->descriptor_size < ZBL6_UEFI_MEMORY_DESCRIPTOR_MIN_SIZE ||
	    (runtime->descriptor_size & 7U) != 0 ||
	    runtime->descriptor_count == 0)
		return 0;

	/* Refuses a descriptor larger than the HAL's copy. */
	if (runtime->descriptor_size > ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES)
		return 0;

	/* Refuses more descriptors than the HAL's copy holds. */
	if (runtime->descriptor_count > ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES / runtime->descriptor_size)
		return 0;

	/* Refuses a copy outside the bootstrap's identity map. */
	bytes = (uint64_t)runtime->descriptor_count * runtime->descriptor_size;
	placed = low_array_valid(runtime->descriptors, runtime->descriptor_count, runtime->descriptor_size);
	if (!placed)
		return 0;

	/* Refuses a copy the loader did not keep for the kernel. */
	covered = allocation_covers(memory, allocations, runtime->descriptors, bytes, 0);
	if (!covered)
		return 0;

	/* Succeeded: the copy can be read whole. */
	return 1;
}

/*
 * Validates the runtime descriptors a version-eight handoff carried.
 *
 * Every range must be whole pages, lie inside the runtime window at the
 * address the loader gave the firmware, follow the previous range there,
 * and the system table must lie in one of them.
 */
int
zbl6_uefi_runtime_descriptors_valid(
	const struct zbl6_uefi_runtime_handoff *runtime,
	const uint8_t *descriptors)
{
	const uint8_t *descriptor;
	uint64_t physical;
	uint64_t virtual_start;
	uint64_t pages;
	uint64_t bytes;
	uint64_t window_end;
	uint64_t previous_end;
	uint32_t index;
	int holds_table;

	/* Starts below the window with no range holding the table yet. */
	window_end = ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE;
	previous_end = ZBL6_UEFI_RUNTIME_VIRTUAL_BASE;
	holds_table = 0;

	/* Checks every descriptor in the order the loader gave them their addresses. */
	for (index = 0; index < runtime->descriptor_count; index++) {
		/* Reads the physical start, the virtual start and the page count. */
		descriptor = descriptors + (size_t)index * runtime->descriptor_size;
		__builtin_memcpy(&physical, descriptor + 8, sizeof(physical));
		__builtin_memcpy(&virtual_start, descriptor + 16, sizeof(virtual_start));
		__builtin_memcpy(&pages, descriptor + 24, sizeof(pages));

		/* Refuses an empty range or one larger than the window. */
		if (pages == 0 || pages > ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE / ZBL6_PAGE_SIZE)
			return 0;

		/* Refuses an unaligned range or one that wraps physical memory. */
		bytes = pages * ZBL6_PAGE_SIZE;
		if (((physical | virtual_start) & (ZBL6_PAGE_SIZE - 1U)) != 0 ||
		    physical > UINT64_MAX - bytes)
			return 0;

		/* Refuses a range before the previous one or past the window's end. */
		if (virtual_start < previous_end ||
		    virtual_start > window_end ||
		    bytes > window_end - virtual_start)
			return 0;

		/* The next range starts no lower than this one ends. */
		previous_end = virtual_start + bytes;

		/* Notes the range that holds the system table. */
		if (runtime->system_table >= physical &&
		    runtime->system_table - physical < bytes)
			holds_table = 1;
	}

	/* Refuses descriptors none of which holds the system table. */
	if (!holds_table)
		return 0;

	/* Succeeded: every range has its place in the window. */
	return 1;
}

/*
 * Classifies a decoded ZBL6 handoff envelope.
 */
enum zbl6_handoff_form
zbl6_handoff_classify(
	uint16_t version,
	uint16_t size,
	uint32_t flags)
{
	uint32_t required;
	uint32_t allowed;

	/* Starts with the services required by every legacy UEFI form. */
	required = ZBL6_HANDOFF_FLAG_UEFI |
	    ZBL6_HANDOFF_FLAG_MEMORY_MAP |
	    ZBL6_HANDOFF_FLAG_ACPI_RSDP;

	/* Accepts the original BIOS form only at its minimum size. */
	if (version == ZBL6_HANDOFF_VERSION) {
		/* Accepts an envelope large enough for the legacy BIOS fields. */
		if (size >= ZBL6_HANDOFF_SIZE)
			return ZBL6_HANDOFF_FORM_LEGACY_BIOS;

		/* Rejects a truncated original BIOS envelope. */
		return ZBL6_HANDOFF_FORM_INVALID;
	}

	/* Requires the original UEFI service flags for version two. */
	if (version == ZBL6_HANDOFF_V2_VERSION) {
		/* Accepts a complete envelope carrying every required service. */
		if (size >= ZBL6_HANDOFF_V2_SIZE &&
		    (flags & required) == required)
			return ZBL6_HANDOFF_FORM_LEGACY_UEFI;

		/* Rejects an incomplete version-two UEFI envelope. */
		return ZBL6_HANDOFF_FORM_INVALID;
	}

	/* Adds the framebuffer contract introduced by version three. */
	if (version == ZBL6_HANDOFF_V3_VERSION) {
		required |= ZBL6_HANDOFF_FLAG_FRAMEBUFFER;

		/* Accepts a complete envelope carrying every required service. */
		if (size >= ZBL6_HANDOFF_V3_SIZE &&
		    (flags & required) == required)
			return ZBL6_HANDOFF_FORM_LEGACY_UEFI;

		/* Rejects an incomplete version-three UEFI envelope. */
		return ZBL6_HANDOFF_FORM_INVALID;
	}

	/* Adds the boot-volume identity contract introduced by version four. */
	if (version == ZBL6_HANDOFF_V4_VERSION) {
		required |= ZBL6_HANDOFF_FLAG_FRAMEBUFFER |
		    ZBL6_HANDOFF_FLAG_BOOT_UUID;

		/* Accepts a complete envelope carrying every required service. */
		if (size >= ZBL6_HANDOFF_V4_SIZE &&
		    (flags & required) == required)
			return ZBL6_HANDOFF_FORM_LEGACY_UEFI;

		/* Rejects an incomplete version-four UEFI envelope. */
		return ZBL6_HANDOFF_FORM_INVALID;
	}

	/* V7 is UEFI-only and retains the complete V6 ownership envelope. */
	if (version == ZBL6_HANDOFF_V7_VERSION) {
		required |= ZBL6_HANDOFF_FLAG_FRAMEBUFFER |
		    ZBL6_HANDOFF_FLAG_BOOT_UUID | ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS |
		    ZBL6_HANDOFF_FLAG_BOOT_ALLOCATIONS;
		if (size == ZBL6_HANDOFF_V7_UEFI_SIZE && flags == required)
			return ZBL6_HANDOFF_FORM_V7_UEFI;
		return ZBL6_HANDOFF_FORM_INVALID;
	}

	/*
	 * V8 retains V7 and may carry the firmware's runtime services.  Its
	 * framebuffer is optional: a firmware that drives no display, as on a
	 * machine without a monitor, gives the loader none to hand over.
	 */
	if (version == ZBL6_HANDOFF_V8_VERSION) {
		required |= ZBL6_HANDOFF_FLAG_BOOT_UUID |
		    ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS |
		    ZBL6_HANDOFF_FLAG_BOOT_ALLOCATIONS;
		allowed = required |
		    ZBL6_HANDOFF_FLAG_FRAMEBUFFER |
		    ZBL6_HANDOFF_FLAG_UEFI_RUNTIME;

		/* Accepts the exact size with the V7 flags, and the optional framebuffer and runtime flags. */
		if (size == ZBL6_HANDOFF_V8_UEFI_SIZE &&
		    (flags & required) == required &&
		    (flags & ~allowed) == 0U)
			return ZBL6_HANDOFF_FORM_V8_UEFI;

		/* Rejects every other version-eight representation. */
		return ZBL6_HANDOFF_FORM_INVALID;
	}

	/* Version six retains both prefixes and requires explicit ownership. */
	if (version == ZBL6_HANDOFF_V6_VERSION) {
		if (size == ZBL6_HANDOFF_V6_BIOS_SIZE) {
			required = ZBL6_HANDOFF_FLAG_MEMORY_MAP |
			    ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS |
			    ZBL6_HANDOFF_FLAG_BOOT_ALLOCATIONS;
			allowed = required | ZBL6_HANDOFF_FLAG_FRAMEBUFFER |
			    ZBL6_HANDOFF_FLAG_BOOT_UUID;
			if ((flags & required) == required && (flags & ~allowed) == 0U)
				return ZBL6_HANDOFF_FORM_V6_BIOS;
		} else if (size == ZBL6_HANDOFF_V6_UEFI_SIZE) {
			required |= ZBL6_HANDOFF_FLAG_FRAMEBUFFER |
			    ZBL6_HANDOFF_FLAG_BOOT_UUID |
			    ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS |
			    ZBL6_HANDOFF_FLAG_BOOT_ALLOCATIONS;
			if (flags == required)
				return ZBL6_HANDOFF_FORM_V6_UEFI;
		}
		return ZBL6_HANDOFF_FORM_INVALID;
	}

	/* Rejects versions outside the supported legacy and version-five set. */
	if (version != ZBL6_HANDOFF_V5_VERSION)
		return ZBL6_HANDOFF_FORM_INVALID;

	/* Recognizes the compact version-five BIOS envelope exactly. */
	if (size == ZBL6_HANDOFF_V5_BIOS_SIZE) {
		allowed = ZBL6_HANDOFF_FLAG_FRAMEBUFFER |
		    ZBL6_HANDOFF_FLAG_BOOT_UUID |
		    ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS;

		/* Accepts only the mandatory parameter flag and allowed options. */
		if ((flags & ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS) != 0U &&
		    (flags & ~allowed) == 0U)
			return ZBL6_HANDOFF_FORM_V5_BIOS;

		/* Rejects a compact BIOS envelope with invalid flags. */
		return ZBL6_HANDOFF_FORM_INVALID;
	}

	/* Recognizes the exact version-five UEFI envelope and flag set. */
	required |= ZBL6_HANDOFF_FLAG_FRAMEBUFFER |
	    ZBL6_HANDOFF_FLAG_BOOT_UUID |
	    ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS;
	if (size == ZBL6_HANDOFF_V5_UEFI_SIZE && flags == required)
		return ZBL6_HANDOFF_FORM_V5_UEFI;

	/* Rejects every other version-five representation. */
	return ZBL6_HANDOFF_FORM_INVALID;
}

/*
 * Validates and classifies a raw ZBL6 handoff envelope.
 */
enum zbl6_handoff_form
zbl6_handoff_classify_raw(
	const void *raw_handoff)
{
	const struct zbl6_handoff *bios;
	const struct zbl6_handoff_v2 *uefi;
	enum zbl6_handoff_form form;
	uint32_t flags;

	/* Interprets the shared prefix through both defined envelope layouts. */
	bios = raw_handoff;
	uefi = raw_handoff;

	/* Requires a present handoff with the protocol magic. */
	if (bios == NULL || bios->magic != ZBL6_HANDOFF_MAGIC)
		return ZBL6_HANDOFF_FORM_INVALID;

	/* Reads flags at the offset selected by the encoded envelope form. */
	if (bios->version == ZBL6_HANDOFF_VERSION ||
	    (bios->version == ZBL6_HANDOFF_V5_VERSION &&
	    bios->size == ZBL6_HANDOFF_V5_BIOS_SIZE) ||
	    (bios->version == ZBL6_HANDOFF_V6_VERSION &&
	    bios->size == ZBL6_HANDOFF_V6_BIOS_SIZE))
		flags = bios->flags;
	else
		flags = uefi->flags;

	/* Classifies the decoded version, size, and selected flags. */
	form = zbl6_handoff_classify(bios->version, bios->size, flags);

	/* Returns the decoded handoff form. */
	return form;
}

/*
 * Validates UEFI partition metadata for a classified handoff version.
 */
int
zbl6_uefi_partition_handoff_valid(
	uint16_t version,
	uint8_t scheme,
	uint8_t root_partition_index,
	uint8_t loader_partition_index,
	uint32_t flags)
{
	/* Requires every accepted envelope to identify UEFI boot. */
	if ((flags & ZBL6_HANDOFF_FLAG_UEFI) == 0U)
		return 0;

	/* Applies the historical MBR ordinal contract to versions two to four. */
	if (version >= ZBL6_HANDOFF_V2_VERSION &&
	    version <= ZBL6_HANDOFF_V4_VERSION) {
		/* Requires the historical MBR partition scheme. */
		if (scheme != ZBL6_PARTITION_SCHEME_MBR)
			return 0;

		/* Requires a one-based primary root partition. */
		if (root_partition_index < 1U || root_partition_index > 4U)
			return 0;

		/* Requires the historical loader partition ordinal. */
		if (loader_partition_index != 2U)
			return 0;

		/* Reports valid historical UEFI partition metadata. */
		return 1;
	}

	/* Requires version five and its authoritative boot-volume UUID. */
	if ((version != ZBL6_HANDOFF_V5_VERSION &&
	    version != ZBL6_HANDOFF_V6_VERSION &&
	    version != ZBL6_HANDOFF_V7_VERSION &&
	    version != ZBL6_HANDOFF_V8_VERSION) ||
	    (flags & ZBL6_HANDOFF_FLAG_BOOT_UUID) == 0U)
		return 0;

	/*
	 * Version five carries only the selected FAT's actual partition-table
	 * style.  Its UUID, not either historically overloaded ordinal, is
	 * authoritative.
	 */
	if (scheme == ZBL6_PARTITION_SCHEME_MBR ||
	    scheme == ZBL6_PARTITION_SCHEME_GPT) {
		/* Requires unspecified ordinals and the authoritative UUID flag. */
		if (root_partition_index != ZBL6_PARTITION_INDEX_UNKNOWN ||
		    loader_partition_index != ZBL6_PARTITION_INDEX_UNKNOWN ||
		    (flags & ZBL6_HANDOFF_FLAG_BOOT_UUID) == 0U)
			return 0;

		/* Reports valid version-five partition metadata. */
		return 1;
	}

	/* Rejects every unsupported partition-table style. */
	return 0;
}

/*
 * Tells whether a UEFI handoff of a version carries a framebuffer.
 *
 * Version two has no framebuffer fields.  Versions three to seven always
 * carry one, so their framebuffer flag must be set.  Version eight carries
 * one only when its framebuffer flag is set: a firmware that drives no
 * display gives the loader no framebuffer to hand over.
 */
enum zbl6_framebuffer_handoff
zbl6_uefi_framebuffer_handoff(
	uint16_t version,
	uint32_t flags)
{
	int flagged;

	/* Version two has no framebuffer fields at all. */
	if (version < ZBL6_HANDOFF_V3_VERSION)
		return ZBL6_FRAMEBUFFER_HANDOFF_NONE;

	/* Reads whether the loader says the framebuffer fields are filled. */
	flagged = 0;
	if ((flags & ZBL6_HANDOFF_FLAG_FRAMEBUFFER) != 0U)
		flagged = 1;

	/* A flagged framebuffer is carried by every version that has the fields. */
	if (flagged)
		return ZBL6_FRAMEBUFFER_HANDOFF_PRESENT;

	/* Version eight may leave the framebuffer out. */
	if (version == ZBL6_HANDOFF_V8_VERSION)
		return ZBL6_FRAMEBUFFER_HANDOFF_NONE;

	/* Refuses an earlier version that lost the framebuffer it must carry. */
	return ZBL6_FRAMEBUFFER_HANDOFF_MISSING;
}

/*
 * Checks the geometry of a framebuffer a loader handed over.
 *
 * The pixels must be 32-bit RGBX or BGRX, the rows at least as wide as the
 * picture, and the whole picture inside the extent, which must fit the
 * HAL's framebuffer window from the offset of its base in a 2 MiB page.
 */
enum zbl6_framebuffer_geometry
zbl6_framebuffer_geometry_check(
	uint64_t base,
	uint64_t size,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	uint32_t format)
{
	uint64_t offset;
	uint64_t required;

	/* Derives the large-page offset before validating the extent. */
	offset = base & 0x1fffffULL;

	/* Refuses an empty or wrapping extent and an empty picture. */
	if (size == 0 ||
	    base > UINT64_MAX - size ||
	    width == 0 ||
	    height == 0)
		return ZBL6_FRAMEBUFFER_GEOMETRY_INVALID;

	/* Refuses rows narrower than the picture. */
	if (stride < width)
		return ZBL6_FRAMEBUFFER_GEOMETRY_INVALID;

	/* Refuses a pixel layout the HAL does not draw. */
	if (format != ZBL6_FRAMEBUFFER_RGBX8888 &&
	    format != ZBL6_FRAMEBUFFER_BGRX8888)
		return ZBL6_FRAMEBUFFER_GEOMETRY_INVALID;

	/* Refuses a picture whose byte count overflows. */
	if (stride > UINT64_MAX / 4U / height)
		return ZBL6_FRAMEBUFFER_GEOMETRY_INVALID;

	/* Requires the pixel payload inside the supplied mapping window. */
	required = (uint64_t)stride * height * 4U;
	if (required > size || size > 0x3e000000ULL - offset)
		return ZBL6_FRAMEBUFFER_EXTENT_INVALID;

	/* Succeeded: the HAL can map and draw the framebuffer. */
	return ZBL6_FRAMEBUFFER_GEOMETRY_VALID;
}

/*
 * Finds the loader's text screen record: at its offset in the bootstrap block,
 * the UEFI loader's allocation that holds the bootstrap page tables, when that
 * block reaches past the record and lies in the bootstrap's identity map.
 */
int
zbl6_text_screen_address(
	const struct zbl6_memory_handoff *memory,
	const struct zbl6_boot_allocation *allocations,
	uint64_t *address)
{
	const struct zbl6_boot_allocation *allocation;
	uint64_t end;
	uint32_t i;

	/* Refuses a missing argument, a boot the UEFI loader did not make, or too many allocations. */
	if (memory == NULL || allocations == NULL || address == NULL)
		return 0;
	if (memory->source != ZBL6_MEMORY_SOURCE_UEFI)
		return 0;
	if (memory->allocation_count > ZBL6_MAX_BOOT_ALLOCATIONS)
		return 0;

	/* The record ends this many bytes into the block. */
	end = (uint64_t)ZBL6_TEXT_SCREEN_OFFSET + sizeof(struct zbl6_text_screen);

	/* The bootstrap block is the one that holds the page tables the bootstrap runs on. */
	for (i = 0; i < memory->allocation_count; i++) {
		allocation = &allocations[i];
		if (allocation->owner != ZBL6_BOOT_OWNER_BOOTSTRAP)
			continue;
		if (memory->bootstrap_cr3 < allocation->base)
			continue;
		if (memory->bootstrap_cr3 - allocation->base >= allocation->size)
			continue;

		/* A block too short for the record, or past what the bootstrap maps, holds none. */
		if (allocation->size < end)
			return 0;
		if (allocation->base > ZBL6_BOOTSTRAP_LIMIT - end)
			return 0;

		*address = allocation->base + ZBL6_TEXT_SCREEN_OFFSET;

		/* Succeeded: the record's place can be read whole. */
		return 1;
	}

	/* No bootstrap block. */
	return 0;
}

/*
 * Checks every field of a copy of the text screen record against the
 * framebuffer and the grid of the early console, and every character.  A
 * record that fails is not used; nothing about it stops the boot.
 */
int
zbl6_text_screen_valid(
	const struct zbl6_text_screen *screen,
	const struct zbl6_framebuffer *framebuffer,
	const struct zbl6_text_grid *grid)
{
	const uint8_t *bytes;
	uint8_t sum;
	uint8_t character;
	size_t index;
	uint32_t row;
	uint32_t column;

	/* Refuses a missing argument. */
	if (screen == NULL || framebuffer == NULL || grid == NULL)
		return 0;

	/* Refuses another record, version or size. */
	if (screen->magic != ZBL6_TEXT_SCREEN_MAGIC)
		return 0;
	if (screen->version != ZBL6_TEXT_SCREEN_VERSION)
		return 0;
	if (screen->size != sizeof(*screen))
		return 0;

	/* Refuses a record whose bytes do not add up to zero. */
	bytes = (const uint8_t *)screen;
	sum = 0U;
	for (index = 0; index < sizeof(*screen); index++)
		sum = (uint8_t)(sum + bytes[index]);
	if (sum != 0U)
		return 0;

	/* Refuses a screen drawn on another framebuffer. */
	if (screen->framebuffer_base != framebuffer->physical_base)
		return 0;
	if (screen->width != framebuffer->width)
		return 0;
	if (screen->height != framebuffer->height)
		return 0;
	if (screen->stride != framebuffer->stride)
		return 0;
	if (screen->format != framebuffer->format)
		return 0;

	/* Refuses a grid the record cannot hold. */
	if (grid->columns != ZBL6_TEXT_SCREEN_COLUMNS)
		return 0;
	if (grid->rows == 0U || grid->rows > ZBL6_TEXT_SCREEN_ROWS)
		return 0;

	/* Refuses another grid. */
	if (screen->scale != grid->scale)
		return 0;
	if (screen->columns != grid->columns)
		return 0;
	if (screen->rows != grid->rows)
		return 0;
	if (screen->left != grid->left)
		return 0;
	if (screen->top != grid->top)
		return 0;

	/* Refuses a cursor outside the grid. */
	if (screen->cursor_row >= grid->rows)
		return 0;
	if (screen->cursor_column >= grid->columns)
		return 0;

	/* Refuses a character the console does not draw. */
	for (row = 0; row < ZBL6_TEXT_SCREEN_ROWS; row++) {
		for (column = 0; column < ZBL6_TEXT_SCREEN_COLUMNS; column++) {
			character = screen->text[row][column];
			if (character == 0U)
				continue;
			if (character < 0x20U || character > 0x7eU)
				return 0;
		}
	}

	/* Succeeded: the record names what the early console draws. */
	return 1;
}
