/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/bsp-pcat/handoff-validation.c: how the
 * amd64 HAL classifies the UEFI handoff and its framebuffer.  A
 * version-eight handoff is taken with or without the framebuffer flag,
 * but not without any other flag it requires, nor with a flag it does not
 * know.  Earlier versions still require the framebuffer, and a
 * framebuffer that is flagged is still checked.  The runtime part of a
 * version-eight handoff is checked for where its descriptors are and for
 * how they lie in the runtime window: the window's edge to the byte, a
 * 256 MiB configuration space among them, and a status that says the
 * services stayed.  The loader's text screen record is looked for only in the
 * bootstrap block of a UEFI boot, and only when the block reaches past it.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-handoff-host-test.c -o build/amd64-handoff-host-test && \
 *     ./build/amd64-handoff-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/hal/x86_64/bsp-pcat/handoff-validation.c"

/* The flags every version-eight handoff carries, as the UEFI loader sets them. */
#define V8_REQUIRED (ZBL6_HANDOFF_FLAG_UEFI | \
		     ZBL6_HANDOFF_FLAG_MEMORY_MAP | \
		     ZBL6_HANDOFF_FLAG_ACPI_RSDP | \
		     ZBL6_HANDOFF_FLAG_BOOT_UUID | \
		     ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS | \
		     ZBL6_HANDOFF_FLAG_BOOT_ALLOCATIONS)

/* A framebuffer of 1920x1080 with 32-bit pixels, in one aligned extent. */
#define GOOD_BASE	0x80000000ULL
#define GOOD_WIDTH	1920U
#define GOOD_HEIGHT	1080U
#define GOOD_SIZE	((uint64_t)GOOD_WIDTH * GOOD_HEIGHT * 4U)

static void expect(int condition, const char *what);
static void test_v8_classification(void);
static void test_earlier_versions(void);
static void test_framebuffer_handoff(void);
static void test_framebuffer_geometry(void);
static void test_runtime_envelope(void);
static void test_runtime_descriptors(void);
static void test_kernel_placement(void);
static void test_text_screen_address(void);

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_v8_classification();
	test_earlier_versions();
	test_framebuffer_handoff();
	test_framebuffer_geometry();
	test_runtime_envelope();
	test_runtime_descriptors();
	test_kernel_placement();
	test_text_screen_address();

	/* Reports a failed check. */
	if (failures != 0) {
		printf("amd64-handoff-host-test: %d FAILED\n", failures);
		return EXIT_FAILURE;
	}

	/* Succeeded: every check passed. */
	printf("amd64-handoff-host-test: PASS\n");
	return EXIT_SUCCESS;
}

/* Counts and names a failed check. */
static void
expect(
	int condition,
	const char *what)
{
	/* A check that holds says nothing. */
	if (condition)
		return;

	/* Names the failed check and counts it. */
	printf("FAIL: %s\n", what);
	failures++;
}

/* Classifies version-eight handoffs with and without each flag. */
static void
test_v8_classification(
	void)
{
	static const uint32_t required[] = {
		ZBL6_HANDOFF_FLAG_UEFI,
		ZBL6_HANDOFF_FLAG_MEMORY_MAP,
		ZBL6_HANDOFF_FLAG_ACPI_RSDP,
		ZBL6_HANDOFF_FLAG_BOOT_UUID,
		ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS,
		ZBL6_HANDOFF_FLAG_BOOT_ALLOCATIONS
	};
	enum zbl6_handoff_form form;
	uint32_t flags;
	unsigned index;

	/* A handoff with a framebuffer, as with a monitor. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER);
	expect(form == ZBL6_HANDOFF_FORM_V8_UEFI, "V8 with framebuffer accepted");

	/* A handoff without a framebuffer, as without a monitor. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED);
	expect(form == ZBL6_HANDOFF_FORM_V8_UEFI, "V8 without framebuffer accepted");

	/* Either one with the firmware's runtime services. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_UEFI_RUNTIME);
	expect(form == ZBL6_HANDOFF_FORM_V8_UEFI, "V8 without framebuffer, with runtime accepted");
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER | ZBL6_HANDOFF_FLAG_UEFI_RUNTIME);
	expect(form == ZBL6_HANDOFF_FORM_V8_UEFI, "V8 with framebuffer and runtime accepted");

	/* Every other required flag stays required, with or without the framebuffer. */
	for (index = 0; index < sizeof(required) / sizeof(required[0]); index++) {
		flags = V8_REQUIRED & ~required[index];
		form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, flags);
		expect(form == ZBL6_HANDOFF_FORM_INVALID, "V8 without a required flag refused");

		flags |= ZBL6_HANDOFF_FLAG_FRAMEBUFFER;
		form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, flags);
		expect(form == ZBL6_HANDOFF_FORM_INVALID, "V8 with framebuffer, without a required flag refused");
	}

	/* An unknown flag is refused, with or without the framebuffer. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED | (1U << 8));
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V8 with an unknown flag refused");
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER | (1U << 31));
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V8 with framebuffer and an unknown flag refused");

	/* The size stays exact. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V7_UEFI_SIZE, V8_REQUIRED);
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V8 of the V7 size refused");
}

/* Classifies earlier UEFI versions, which still require the framebuffer. */
static void
test_earlier_versions(
	void)
{
	enum zbl6_handoff_form form;

	/* Version seven with and without its framebuffer. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V7_VERSION, ZBL6_HANDOFF_V7_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER);
	expect(form == ZBL6_HANDOFF_FORM_V7_UEFI, "V7 with framebuffer accepted");
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V7_VERSION, ZBL6_HANDOFF_V7_UEFI_SIZE, V8_REQUIRED);
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V7 without framebuffer refused");

	/* Version six UEFI with and without its framebuffer. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V6_VERSION, ZBL6_HANDOFF_V6_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER);
	expect(form == ZBL6_HANDOFF_FORM_V6_UEFI, "V6 UEFI with framebuffer accepted");
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V6_VERSION, ZBL6_HANDOFF_V6_UEFI_SIZE, V8_REQUIRED);
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V6 UEFI without framebuffer refused");

	/* Version three without its framebuffer. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V3_VERSION, ZBL6_HANDOFF_V3_SIZE, ZBL6_HANDOFF_FLAG_UEFI | ZBL6_HANDOFF_FLAG_MEMORY_MAP | ZBL6_HANDOFF_FLAG_ACPI_RSDP);
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V3 without framebuffer refused");
}

/* Tells which UEFI handoffs carry a framebuffer for the HAL to check. */
static void
test_framebuffer_handoff(
	void)
{
	/* Version eight carries one only when flagged. */
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V8_VERSION, V8_REQUIRED) == ZBL6_FRAMEBUFFER_HANDOFF_NONE,
	       "V8 without the flag carries no framebuffer");
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V8_VERSION, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER) == ZBL6_FRAMEBUFFER_HANDOFF_PRESENT,
	       "V8 with the flag carries a framebuffer");

	/* Versions three to seven must carry one. */
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V7_VERSION, V8_REQUIRED) == ZBL6_FRAMEBUFFER_HANDOFF_MISSING,
	       "V7 without the flag is missing its framebuffer");
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V3_VERSION, 0U) == ZBL6_FRAMEBUFFER_HANDOFF_MISSING,
	       "V3 without the flag is missing its framebuffer");
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V5_VERSION, ZBL6_HANDOFF_FLAG_FRAMEBUFFER) == ZBL6_FRAMEBUFFER_HANDOFF_PRESENT,
	       "V5 with the flag carries a framebuffer");

	/* Version two has no framebuffer fields. */
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V2_VERSION, ZBL6_HANDOFF_FLAG_FRAMEBUFFER) == ZBL6_FRAMEBUFFER_HANDOFF_NONE,
	       "V2 carries no framebuffer");
}

/* Checks the geometry of a flagged framebuffer. */
static void
test_framebuffer_geometry(
	void)
{
	enum zbl6_framebuffer_geometry geometry;

	/* A framebuffer the HAL can map and draw. */
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, GOOD_SIZE, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH, ZBL6_FRAMEBUFFER_BGRX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_VALID, "good framebuffer accepted");

	/* A flagged framebuffer whose fields are all zero, as a loader that forgot to fill them. */
	geometry = zbl6_framebuffer_geometry_check(0U, 0U, 0U, 0U, 0U, 0U);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_INVALID, "zero framebuffer refused");

	/* Bad pictures, rows and layouts. */
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, GOOD_SIZE, 0U, GOOD_HEIGHT, GOOD_WIDTH, ZBL6_FRAMEBUFFER_BGRX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_INVALID, "zero width refused");
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, GOOD_SIZE, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH - 1U, ZBL6_FRAMEBUFFER_BGRX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_INVALID, "rows narrower than the picture refused");
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, GOOD_SIZE, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH, 3U);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_INVALID, "unknown pixel layout refused");
	geometry = zbl6_framebuffer_geometry_check(UINT64_MAX - 4095U, GOOD_SIZE, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH, ZBL6_FRAMEBUFFER_BGRX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_INVALID, "wrapping extent refused");

	/* Pictures outside their extent, and extents outside the window. */
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, GOOD_SIZE - 4U, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH, ZBL6_FRAMEBUFFER_RGBX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_EXTENT_INVALID, "picture larger than its extent refused");
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, 0x3f000000ULL, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH, ZBL6_FRAMEBUFFER_RGBX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_EXTENT_INVALID, "extent larger than the window refused");
}

/* The runtime window's size in pages, and a descriptor as the loader copies it. */
#define WINDOW_PAGES	(ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE / 4096ULL)
#define DESCRIPTOR_SIZE	48U

/* Writes one descriptor's physical start, virtual start and page count. */
static void
descriptor_set(
	uint8_t *descriptors,
	uint32_t index,
	uint64_t physical,
	uint64_t virtual_start,
	uint64_t pages)
{
	uint8_t *descriptor;

	descriptor = descriptors + (size_t)index * DESCRIPTOR_SIZE;
	memset(descriptor, 0, DESCRIPTOR_SIZE);
	memcpy(descriptor + 8, &physical, sizeof(physical));
	memcpy(descriptor + 16, &virtual_start, sizeof(virtual_start));
	memcpy(descriptor + 24, &pages, sizeof(pages));
}

/* Checks where the runtime part says its descriptors are. */
static void
test_runtime_envelope(
	void)
{
	struct zbl6_uefi_runtime_handoff runtime;
	struct zbl6_memory_handoff memory;
	struct zbl6_boot_allocation allocations[1];

	/* One reservation holds the descriptors the loader copied to the low block. */
	memset(&memory, 0, sizeof(memory));
	memory.allocation_count = 1;
	memory.allocation_entry_size = ZBL6_BOOT_ALLOCATION_SIZE;
	allocations[0].base = 0x1000;
	allocations[0].size = 0x10000;
	allocations[0].owner = ZBL6_BOOT_OWNER_LOADER;
	allocations[0].lifetime = ZBL6_BOOT_AFTER_HANDOFF;

	/* A record as the loader fills it when the services were moved. */
	memset(&runtime, 0, sizeof(runtime));
	runtime.system_table = 0x6e000000ULL;
	runtime.descriptors = 0xb000;
	runtime.descriptor_count = 6;
	runtime.descriptor_size = DESCRIPTOR_SIZE;
	runtime.descriptor_version = 1;
	expect(zbl6_uefi_runtime_envelope_valid(&runtime, &memory, allocations), "moved runtime services accepted");

	/* A status that says the services stayed is refused, whatever else is filled. */
	runtime.status = ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_WINDOW, 297U);
	expect(!zbl6_uefi_runtime_envelope_valid(&runtime, &memory, allocations), "a runtime status of window too small refused");
	runtime.status = ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_REFUSED, 2U);
	expect(!zbl6_uefi_runtime_envelope_valid(&runtime, &memory, allocations), "a runtime status of refused refused");
	runtime.status = 0;

	/* A record without a system table, descriptors the low block does not hold, or none. */
	runtime.system_table = 0;
	expect(!zbl6_uefi_runtime_envelope_valid(&runtime, &memory, allocations), "no system table refused");
	runtime.system_table = 0x6e000000ULL;
	runtime.descriptors = 0x20000;
	expect(!zbl6_uefi_runtime_envelope_valid(&runtime, &memory, allocations), "descriptors outside every reservation refused");
	runtime.descriptors = 0xb000;
	runtime.descriptor_count = 0;
	expect(!zbl6_uefi_runtime_envelope_valid(&runtime, &memory, allocations), "no descriptors refused");
	runtime.descriptor_count = 6;

	/* The copy limit: 170 descriptors of 48 bytes fit 8 KiB and 171 do not. */
	runtime.descriptor_count = 170;
	expect(zbl6_uefi_runtime_envelope_valid(&runtime, &memory, allocations), "170 descriptors accepted");
	runtime.descriptor_count = 171;
	expect(!zbl6_uefi_runtime_envelope_valid(&runtime, &memory, allocations), "171 descriptors refused");
	runtime.descriptor_count = 6;
	runtime.descriptor_size = 44;
	expect(!zbl6_uefi_runtime_envelope_valid(&runtime, &memory, allocations), "an unaligned descriptor size refused");
}

/* Checks how the runtime descriptors lie in the window. */
static void
test_runtime_descriptors(
	void)
{
	static uint8_t descriptors[6 * DESCRIPTOR_SIZE];
	struct zbl6_uefi_runtime_handoff runtime;
	uint64_t base;
	uint64_t ecam;

	base = ZBL6_UEFI_RUNTIME_VIRTUAL_BASE;
	ecam = 256ULL * 0x100000ULL;
	memset(&runtime, 0, sizeof(runtime));
	runtime.system_table = 0x6e000000ULL;
	runtime.descriptor_size = DESCRIPTOR_SIZE;

	/* The window is 1 GiB. */
	expect(ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE == 0x40000000ULL, "the runtime window is 1 GiB");

	/* Runtime code and data, then a 256 MiB configuration space, then the flash: all in the window. */
	runtime.descriptor_count = 4;
	descriptor_set(descriptors, 0, 0x6e000000ULL, base, 0x800);
	descriptor_set(descriptors, 1, 0x6e800000ULL, base + 0x800000ULL, 0xc00);
	descriptor_set(descriptors, 2, 0xc0000000ULL, base + 0x1400000ULL, ecam / 4096ULL);
	descriptor_set(descriptors, 3, 0xff000000ULL, base + 0x1400000ULL + ecam, 0x1000);
	expect(zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "a client firmware's ranges accepted");

	/* A range that ends exactly at the window's end is accepted and one page more is not. */
	runtime.descriptor_count = 2;
	descriptor_set(descriptors, 0, 0x6e000000ULL, base, 0x10);
	descriptor_set(descriptors, 1, 0xc0000000ULL, base + 0x10000ULL, WINDOW_PAGES - 0x10);
	expect(zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "a range ending at the window's end accepted");
	descriptor_set(descriptors, 1, 0xc0000000ULL, base + 0x10000ULL, WINDOW_PAGES - 0x10 + 1U);
	expect(!zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "a range one page past the window's end refused");

	/* One range of the whole window, and one page more than the window. */
	runtime.descriptor_count = 1;
	descriptor_set(descriptors, 0, 0x6e000000ULL, base, WINDOW_PAGES);
	expect(zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "a range of the whole window accepted");
	descriptor_set(descriptors, 0, 0x6e000000ULL, base, WINDOW_PAGES + 1U);
	expect(!zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "a range of one page over the window refused");

	/* A range before the window, and ranges out of order or overlapping. */
	runtime.descriptor_count = 1;
	descriptor_set(descriptors, 0, 0x6e000000ULL, base - 0x1000ULL, 0x10);
	expect(!zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "a range below the window refused");
	runtime.descriptor_count = 2;
	descriptor_set(descriptors, 0, 0x6e000000ULL, base + 0x10000ULL, 0x10);
	descriptor_set(descriptors, 1, 0x6e100000ULL, base, 0x10);
	expect(!zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "ranges out of order refused");

	/* A system table that no range holds, with the last byte of a range held and the one past it not. */
	runtime.descriptor_count = 1;
	descriptor_set(descriptors, 0, 0x6e000000ULL, base, 0x10);
	runtime.system_table = 0x6e000000ULL + 0x10000ULL - 1U;
	expect(zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "a system table at a range's last byte accepted");
	runtime.system_table = 0x6e000000ULL + 0x10000ULL;
	expect(!zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "a system table past the ranges refused");
	runtime.system_table = 0xc0000000ULL;
	expect(!zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "a system table outside every range refused");

	/* An empty range, an unaligned one, and one that wraps physical memory. */
	runtime.system_table = 0x6e000000ULL;
	descriptor_set(descriptors, 0, 0x6e000000ULL, base, 0);
	expect(!zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "an empty range refused");
	descriptor_set(descriptors, 0, 0x6e000000ULL, base + 0x800ULL, 0x10);
	expect(!zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "an unaligned range refused");
	descriptor_set(descriptors, 0, UINT64_MAX - 0x7fffULL, base, 0x10);
	expect(!zbl6_uefi_runtime_descriptors_valid(&runtime, descriptors), "a range wrapping physical memory refused");
}

/* Checks the kernel placement at the edges of the size and window limits. */
static void
test_kernel_placement(
	void)
{
	const uint64_t start = AMD64_KERNEL_LINK_PHYS_START;
	const uint64_t top = AMD64_KERNEL_PHYS_LIMIT - AMD64_KERNEL_MAX_BYTES;

	/* The largest image at the linked address is taken, one page more is not. */
	expect(zbl6_kernel_placement_valid(start, start + AMD64_KERNEL_MAX_BYTES),
	    "an image of the maximum size accepted");
	expect(!zbl6_kernel_placement_valid(start, start + AMD64_KERNEL_MAX_BYTES + 0x1000ULL),
	    "an image one page over the maximum size refused");

	/* The largest image ending exactly at the window's edge is taken. */
	expect(zbl6_kernel_placement_valid(top, AMD64_KERNEL_PHYS_LIMIT),
	    "a maximum image ending at the window's edge accepted");

	/* One 2 MiB step further puts it past the window. */
	expect(!zbl6_kernel_placement_valid(top + AMD64_KERNEL_PHYS_ALIGN,
	    top + AMD64_KERNEL_PHYS_ALIGN + AMD64_KERNEL_MAX_BYTES),
	    "a maximum image past the window refused");

	/* A start below the linked address or off the 2 MiB alignment is refused. */
	expect(!zbl6_kernel_placement_valid(start - AMD64_KERNEL_PHYS_ALIGN, start),
	    "a start below the linked address refused");
	expect(!zbl6_kernel_placement_valid(start + 0x1000ULL, start + 0x2000ULL),
	    "an unaligned start refused");
}

/* Where the loader's text screen record may be read from. */
static void
test_text_screen_address(
	void)
{
	struct zbl6_memory_handoff memory;
	struct zbl6_boot_allocation allocations[2];
	uint64_t address;
	int placed;

	/* A UEFI boot's low block of sixteen pages, after the kernel's allocation. */
	memset(&memory, 0, sizeof(memory));
	memset(allocations, 0, sizeof(allocations));
	memory.source = ZBL6_MEMORY_SOURCE_UEFI;
	memory.allocation_count = 2U;
	memory.bootstrap_cr3 = 0x91000ULL;
	allocations[0].base = 0x200000ULL;
	allocations[0].size = 0x400000ULL;
	allocations[0].owner = ZBL6_BOOT_OWNER_KERNEL;
	allocations[1].base = 0x90000ULL;
	allocations[1].size = 0x10000ULL;
	allocations[1].owner = ZBL6_BOOT_OWNER_BOOTSTRAP;
	address = 0;
	placed = zbl6_text_screen_address(&memory, allocations, &address);
	expect(placed == 1 && address == 0x9a200ULL, "text screen at 0xa200 of the low block");

	/* A missing argument. */
	expect(zbl6_text_screen_address(NULL, allocations, &address) == 0, "text screen without memory");
	expect(zbl6_text_screen_address(&memory, NULL, &address) == 0, "text screen without allocations");
	expect(zbl6_text_screen_address(&memory, allocations, NULL) == 0, "text screen without an address");

	/* A BIOS boot, and more allocations than the envelope takes. */
	memory.source = ZBL6_MEMORY_SOURCE_BIOS_E820;
	expect(zbl6_text_screen_address(&memory, allocations, &address) == 0, "text screen of a BIOS boot");
	memory.source = ZBL6_MEMORY_SOURCE_UEFI;
	memory.allocation_count = ZBL6_MAX_BOOT_ALLOCATIONS + 1U;
	expect(zbl6_text_screen_address(&memory, allocations, &address) == 0, "text screen with too many allocations");
	memory.allocation_count = 2U;

	/* No bootstrap block, and one that does not hold the page tables. */
	allocations[1].owner = ZBL6_BOOT_OWNER_LOADER;
	expect(zbl6_text_screen_address(&memory, allocations, &address) == 0, "text screen without a bootstrap block");
	allocations[1].owner = ZBL6_BOOT_OWNER_BOOTSTRAP;
	memory.bootstrap_cr3 = 0x8f000ULL;
	expect(zbl6_text_screen_address(&memory, allocations, &address) == 0, "text screen with the page tables below the block");
	memory.bootstrap_cr3 = 0xa0000ULL;
	expect(zbl6_text_screen_address(&memory, allocations, &address) == 0, "text screen with the page tables past the block");
	memory.bootstrap_cr3 = 0x91000ULL;

	/* A block that ends before the record does, and the BIOS loader's six pages. */
	allocations[1].size = 0xa000ULL;
	expect(zbl6_text_screen_address(&memory, allocations, &address) == 0, "text screen past a short block");
	allocations[1].size = 0x6000ULL;
	expect(zbl6_text_screen_address(&memory, allocations, &address) == 0, "text screen past six pages");
	allocations[1].size = 0xb000ULL;
	expect(zbl6_text_screen_address(&memory, allocations, &address) == 1, "text screen in eleven pages");
	allocations[1].size = 0x10000ULL;

	/* A block above what the bootstrap maps. */
	allocations[1].base = 0x3fff6000ULL;
	memory.bootstrap_cr3 = 0x3fff7000ULL;
	expect(zbl6_text_screen_address(&memory, allocations, &address) == 0, "text screen past the first GiB");
	allocations[1].base = 0x3fff0000ULL;
	memory.bootstrap_cr3 = 0x3fff1000ULL;
	expect(zbl6_text_screen_address(&memory, allocations, &address) == 1, "text screen below the first GiB");
}
