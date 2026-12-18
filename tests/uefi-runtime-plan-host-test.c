/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for bootloader/uefi/runtime-map.c: how the UEFI loader plans
 * the window it gives the firmware's runtime ranges.  Memory maps are built
 * the way client and virtual-machine firmware report them, with descriptors
 * of 48 and 56 bytes, and planned against the loader's 1 GiB window and the
 * 64 MiB window the first loader had.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/uefi-runtime-plan-host-test.c bootloader/uefi/runtime-map.c \
 *     -o build/uefi-runtime-plan-host-test && \
 *     ./build/uefi-runtime-plan-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bootloader/uefi/runtime-map.h"

/* The windows the loader has had, in bytes. */
#define WINDOW_64M	0x04000000ULL
#define WINDOW_1G	ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE

/* The sizes used below. */
#define MIB		0x100000ULL
#define PAGES(bytes)	((bytes) / 4096ULL)

/* The UEFI memory types the maps use. */
#define TYPE_RT_CODE	5U
#define TYPE_RT_DATA	6U
#define TYPE_CONVENTIONAL 7U
#define TYPE_MMIO	11U

/* A map under construction: raw descriptors of one size. */
struct map {
	uint8_t bytes[16384] __attribute__((aligned(8)));
	size_t size;
	size_t stride;
};

static void expect(int condition, const char *what);
static void map_start(struct map *map, size_t stride);
static void map_add(struct map *map, uint32_t type, uint64_t physical, uint64_t length, uint64_t attribute);
static void map_add_runtime(struct map *map, uint32_t type, uint64_t physical, uint64_t length);
static EFI_MEMORY_DESCRIPTOR *copy_at(const uint8_t *copies, size_t stride, uint32_t index);
static void build_ovmf(struct map *map, size_t stride);
static void build_intel(struct map *map, size_t stride);
static void test_ovmf_like(void);
static void test_intel_like(void);
static void test_more_than_the_window(void);
static void test_descriptor_overflow(void);
static void test_no_runtime_ranges(void);
static void test_descriptor_sizes(void);
static void test_adjacent_ranges(void);
static void test_bad_arguments(void);
static void test_message(void);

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
	test_ovmf_like();
	test_intel_like();
	test_more_than_the_window();
	test_descriptor_overflow();
	test_no_runtime_ranges();
	test_descriptor_sizes();
	test_adjacent_ranges();
	test_bad_arguments();
	test_message();

	/* Reports a failed check. */
	if (failures != 0) {
		printf("uefi-runtime-plan-host-test: %d FAILED\n", failures);
		return EXIT_FAILURE;
	}

	/* Succeeded: every check passed. */
	printf("uefi-runtime-plan-host-test: PASS\n");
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

/* Starts an empty map of descriptors of one size. */
static void
map_start(
	struct map *map,
	size_t stride)
{
	memset(map, 0, sizeof(*map));
	map->stride = stride;
}

/* Appends one descriptor; the bytes past its fields stay zero as firmware pads them. */
static void
map_add(
	struct map *map,
	uint32_t type,
	uint64_t physical,
	uint64_t length,
	uint64_t attribute)
{
	EFI_MEMORY_DESCRIPTOR descriptor;

	/* Fills the standard fields. */
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.Type = type;
	descriptor.PhysicalStart = physical;
	descriptor.NumberOfPages = PAGES(length);
	descriptor.Attribute = attribute;

	/* Places it after the others. */
	memcpy(map->bytes + map->size, &descriptor, sizeof(descriptor));
	map->size += map->stride;
}

/* Appends a descriptor with the runtime attribute. */
static void
map_add_runtime(
	struct map *map,
	uint32_t type,
	uint64_t physical,
	uint64_t length)
{
	map_add(map, type, physical, length, EFI_MEMORY_RUNTIME | 0xfULL);
}

/* Reads the descriptor the plan copied at an index. */
static EFI_MEMORY_DESCRIPTOR *
copy_at(
	const uint8_t *copies,
	size_t stride,
	uint32_t index)
{
	return (EFI_MEMORY_DESCRIPTOR *)(uintptr_t)(copies + (size_t)index * stride);
}

/* Builds a map like a virtual machine's firmware: a few MiB of runtime code and data. */
static void
build_ovmf(
	struct map *map,
	size_t stride)
{
	map_start(map, stride);
	map_add(map, TYPE_CONVENTIONAL, 0x100000ULL, 0x7ff00000ULL, 0xfULL);
	map_add_runtime(map, TYPE_RT_CODE, 0x7f000000ULL, 2U * MIB);
	map_add_runtime(map, TYPE_RT_DATA, 0x7f200000ULL, 1U * MIB);
	map_add_runtime(map, TYPE_MMIO, 0xffc00000ULL, 4U * MIB);
}

/*
 * Builds a map like an Intel client firmware: 20 MiB of runtime code and
 * data, the 256 MiB PCIe configuration space, small device ranges and the
 * 16 MiB flash.  The total is 297 MiB.
 */
static void
build_intel(
	struct map *map,
	size_t stride)
{
	map_start(map, stride);
	map_add(map, TYPE_CONVENTIONAL, 0x100000ULL, 0x7ff00000ULL, 0xfULL);
	map_add_runtime(map, TYPE_RT_CODE, 0x6e000000ULL, 8U * MIB);
	map_add_runtime(map, TYPE_RT_DATA, 0x6e800000ULL, 12U * MIB);
	map_add_runtime(map, TYPE_MMIO, 0xc0000000ULL, 256U * MIB);
	map_add_runtime(map, TYPE_MMIO, 0xfe000000ULL, 4U * MIB);
	map_add_runtime(map, TYPE_MMIO, 0xfec00000ULL, 1U * MIB);
	map_add_runtime(map, TYPE_MMIO, 0xff000000ULL, 16U * MIB);
}

/* Plans a map that fits: every range follows the last in the window. */
static void
test_ovmf_like(void)
{
	static struct map map;
	static uint8_t copies[ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES];
	enum zbl_uefi_runtime_result result;
	EFI_MEMORY_DESCRIPTOR *copy;
	uint64_t needed;
	UINTN copied;
	uint32_t count;

	/* The map of a virtual machine fits even the first window. */
	build_ovmf(&map, 48U);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_64M, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_OK, "OVMF-like map fits 64 MiB");
	expect(count == 3U, "OVMF-like map copies its three runtime ranges");
	expect(copied == 3U * 48U, "OVMF-like copy is three descriptors");
	expect(needed == 7U * MIB, "OVMF-like map needs 7 MiB");

	/* The ranges are consecutive from the window's base, in map order. */
	copy = copy_at(copies, 48U, 0);
	expect(copy->VirtualStart == ZBL6_UEFI_RUNTIME_VIRTUAL_BASE, "first range at the window base");
	expect(copy->PhysicalStart == 0x7f000000ULL, "first copy keeps its physical start");
	copy = copy_at(copies, 48U, 1);
	expect(copy->VirtualStart == ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + 2U * MIB, "second range follows the first");
	copy = copy_at(copies, 48U, 2);
	expect(copy->VirtualStart == ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + 3U * MIB, "third range follows the second");
	expect(copy->NumberOfPages == PAGES(4U * MIB), "third copy keeps its page count");

	/* The same map fits the 1 GiB window with the same result. */
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_OK && count == 3U, "OVMF-like map fits 1 GiB");
}

/* Plans a client firmware's map, which the first window refused. */
static void
test_intel_like(void)
{
	static struct map map;
	static uint8_t copies[ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES];
	enum zbl_uefi_runtime_result result;
	EFI_MEMORY_DESCRIPTOR *copy;
	uint64_t needed;
	UINTN copied;
	uint32_t count;

	/* Too large for 64 MiB, and the size it needs is reported. */
	build_intel(&map, 48U);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_64M, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_WINDOW, "Intel-like map does not fit 64 MiB");
	expect(needed == 297U * MIB, "Intel-like map needs 297 MiB");
	expect(zbl_uefi_runtime_mib(needed) == 297U, "Intel-like need rounds to 297 MiB");
	expect(count == 0U && copied == 0U, "a failed plan reports nothing copied");

	/* A failed plan copied only the ranges that lie in the window. */
	memset(copies, 0, sizeof(copies));
	(void)zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_64M, &count, &copied, &needed);
	expect(copy_at(copies, 48U, 0)->PhysicalStart == 0x6e000000ULL, "a failed plan copied the range that fits");
	expect(copy_at(copies, 48U, 2)->PhysicalStart == 0, "a failed plan left the range that does not fit uncopied");

	/* A need that is not a whole number of MiB is rounded up. */
	map_add_runtime(&map, TYPE_RT_DATA, 0x6f000000ULL, 4096U);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, NULL, 0, WINDOW_64M, &count, &copied, &needed);
	expect(needed == 297U * MIB + 4096U && zbl_uefi_runtime_mib(needed) == 298U, "a need of 297 MiB and a page rounds up to 298 MiB");
	map.size -= map.stride;

	/* Fits 1 GiB, with every range copied. */
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_OK, "Intel-like map fits 1 GiB");
	expect(count == 6U, "Intel-like map copies six runtime ranges");
	expect(needed == 297U * MIB, "Intel-like need is unchanged");

	/* The configuration space takes its own 256 MiB part of the window. */
	copy = copy_at(copies, 48U, 2);
	expect(copy->PhysicalStart == 0xc0000000ULL, "configuration space is the third range");
	expect(copy->VirtualStart == ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + 20U * MIB, "configuration space follows the code and data");
	copy = copy_at(copies, 48U, 5);
	expect(copy->VirtualStart + copy->NumberOfPages * 4096ULL ==
	    ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + 297U * MIB, "the last range ends at the total");

	/* A window of exactly the need fits and one page less does not. */
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), 297U * MIB, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_OK, "a window of exactly the need fits");
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), 297U * MIB - 4096U, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_WINDOW, "a window one page short does not fit");
}

/* Plans a map larger than the 1 GiB window. */
static void
test_more_than_the_window(void)
{
	static struct map map;
	static uint8_t copies[ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES];
	enum zbl_uefi_runtime_result result;
	uint64_t needed;
	UINTN copied;
	uint32_t count;

	/* A host bridge window of 1 GiB on top of the runtime code and data. */
	map_start(&map, 48U);
	map_add_runtime(&map, TYPE_RT_CODE, 0x6e000000ULL, 8U * MIB);
	map_add_runtime(&map, TYPE_MMIO, 0x80000000ULL, 1024U * MIB);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_WINDOW, "a map over 1 GiB is refused");
	expect(needed == 1032U * MIB, "the over-large need is the full total");
	expect(zbl_uefi_runtime_mib(needed) == 1032U, "the over-large need rounds to 1032 MiB");

	/* One page over the window is enough to refuse it. */
	map_start(&map, 48U);
	map_add_runtime(&map, TYPE_MMIO, 0x80000000ULL, WINDOW_1G);
	map_add_runtime(&map, TYPE_RT_DATA, 0x6e000000ULL, 4096U);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_WINDOW, "one page over the window is refused");
	expect(needed == WINDOW_1G + 4096U, "one page over is counted");

	/* A page count whose bytes would wrap is refused rather than wrapped. */
	map_start(&map, 48U);
	map_add(&map, TYPE_MMIO, 0x80000000ULL, 4096U, EFI_MEMORY_RUNTIME);
	((EFI_MEMORY_DESCRIPTOR *)(uintptr_t)map.bytes)->NumberOfPages = UINT64_MAX / 2U;
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_WINDOW, "a wrapping page count is refused");
	expect(zbl_uefi_runtime_mib(needed) == 0xffffffU, "a saturated need saturates the status detail");

	/* A page count whose bytes wrap to a small number is not taken for a small range. */
	map_start(&map, 48U);
	map_add(&map, TYPE_MMIO, 0x80000000ULL, 4096U, EFI_MEMORY_RUNTIME);
	((EFI_MEMORY_DESCRIPTOR *)(uintptr_t)map.bytes)->NumberOfPages = (1ULL << 52) + 1U;
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_WINDOW, "a page count that wraps to one page is refused");
}

/* Plans a map with more descriptors than the copy holds. */
static void
test_descriptor_overflow(void)
{
	static struct map map;
	static uint8_t copies[ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES];
	enum zbl_uefi_runtime_result result;
	uint64_t needed;
	UINTN copied;
	uint32_t count;
	uint32_t index;
	size_t limit;

	/* 170 descriptors of 48 bytes are the most 8 KiB holds, and they fit. */
	limit = ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES / 48U;
	expect(limit == 170U, "8 KiB holds 170 descriptors of 48 bytes");
	map_start(&map, 48U);
	for (index = 0; index < limit; index++)
		map_add_runtime(&map, TYPE_RT_DATA, 0x6e000000ULL + (uint64_t)index * 0x2000ULL, 4096U);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_OK && count == 170U, "170 descriptors fit the copy");

	/* The 171st does not, and the window is not blamed. */
	map_add_runtime(&map, TYPE_RT_DATA, 0x6e000000ULL + 170U * 0x2000ULL, 4096U);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_COPY, "171 descriptors overflow the copy");
	expect(needed == 171U * 4096U, "the total still counts every range");

	/* A dry run with no copy buffer is held to the same limit. */
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, NULL, 0, WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_COPY, "a dry run sees the same overflow");

	/* A copy buffer smaller than the limit overflows first. */
	result = zbl_uefi_runtime_plan(map.bytes, 10U * 48U, map.stride, copies, 9U * 48U, WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_COPY, "a small buffer overflows");

	/* When both limits are broken the window is the reason reported. */
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), 64U * 4096U, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_WINDOW, "the window outranks the copy");
}

/* Plans maps with nothing for the firmware at runtime. */
static void
test_no_runtime_ranges(void)
{
	static struct map map;
	static uint8_t copies[ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES];
	enum zbl_uefi_runtime_result result;
	uint64_t needed;
	UINTN copied;
	uint32_t count;

	/* A map without the runtime attribute anywhere. */
	map_start(&map, 48U);
	map_add(&map, TYPE_CONVENTIONAL, 0x100000ULL, 0x7ff00000ULL, 0xfULL);
	map_add(&map, TYPE_MMIO, 0xc0000000ULL, 256U * MIB, 1ULL);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_NONE, "a map without runtime ranges has none");
	expect(needed == 0U && count == 0U, "none needs nothing");

	/* A runtime range of no pages does not count. */
	map_start(&map, 48U);
	map_add(&map, TYPE_RT_DATA, 0x6e000000ULL, 4096U, EFI_MEMORY_RUNTIME);
	((EFI_MEMORY_DESCRIPTOR *)(uintptr_t)map.bytes)->NumberOfPages = 0;
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_NONE, "an empty runtime range is none");

	/* An empty runtime range among real ones is left out of the copy. */
	map_start(&map, 48U);
	map_add_runtime(&map, TYPE_RT_CODE, 0x6e000000ULL, 1U * MIB);
	map_add_runtime(&map, TYPE_RT_DATA, 0x6e100000ULL, 4096U);
	((EFI_MEMORY_DESCRIPTOR *)(uintptr_t)(map.bytes + 48U))->NumberOfPages = 0;
	map_add_runtime(&map, TYPE_RT_DATA, 0x6e200000ULL, 1U * MIB);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_OK && count == 2U && needed == 2U * MIB, "an empty runtime range takes no place");

	/* An empty map. */
	map_start(&map, 48U);
	result = zbl_uefi_runtime_plan(map.bytes, 0, 48U, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_NONE, "an empty map is none");
}

/* Plans the same map with descriptors of 48 and 56 bytes. */
static void
test_descriptor_sizes(void)
{
	static struct map small;
	static struct map large;
	static uint8_t copies_small[ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES];
	static uint8_t copies_large[ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES];
	enum zbl_uefi_runtime_result result_small;
	enum zbl_uefi_runtime_result result_large;
	EFI_MEMORY_DESCRIPTOR *a;
	EFI_MEMORY_DESCRIPTOR *b;
	uint64_t needed_small;
	uint64_t needed_large;
	UINTN copied_small;
	UINTN copied_large;
	uint32_t count_small;
	uint32_t count_large;
	uint32_t index;

	/* The same map in both sizes plans the same, and the copy keeps each size. */
	build_intel(&small, 48U);
	build_intel(&large, 56U);
	result_small = zbl_uefi_runtime_plan(small.bytes, small.size, 48U, copies_small, sizeof(copies_small), WINDOW_1G, &count_small, &copied_small, &needed_small);
	result_large = zbl_uefi_runtime_plan(large.bytes, large.size, 56U, copies_large, sizeof(copies_large), WINDOW_1G, &count_large, &copied_large, &needed_large);
	expect(result_small == ZBL_UEFI_RUNTIME_OK && result_large == ZBL_UEFI_RUNTIME_OK, "both descriptor sizes plan");
	expect(count_small == count_large && needed_small == needed_large, "both sizes count the same ranges");
	expect(copied_small == count_small * 48U && copied_large == count_large * 56U, "each copy keeps its descriptor size");
	for (index = 0; index < count_small; index++) {
		a = copy_at(copies_small, 48U, index);
		b = copy_at(copies_large, 56U, index);
		expect(a->PhysicalStart == b->PhysicalStart && a->VirtualStart == b->VirtualStart, "both sizes give the same addresses");
	}

	/* Both sizes fail the same way on the small window. */
	result_small = zbl_uefi_runtime_plan(small.bytes, small.size, 48U, copies_small, sizeof(copies_small), WINDOW_64M, &count_small, &copied_small, &needed_small);
	result_large = zbl_uefi_runtime_plan(large.bytes, large.size, 56U, copies_large, sizeof(copies_large), WINDOW_64M, &count_large, &copied_large, &needed_large);
	expect(result_small == ZBL_UEFI_RUNTIME_WINDOW && result_large == ZBL_UEFI_RUNTIME_WINDOW, "both sizes need more than 64 MiB");

	/* A descriptor too small, unaligned, or larger than the copy is refused. */
	result_small = zbl_uefi_runtime_plan(small.bytes, small.size, 32U, copies_small, sizeof(copies_small), WINDOW_1G, &count_small, &copied_small, &needed_small);
	expect(result_small == ZBL_UEFI_RUNTIME_DESCRIPTOR_SIZE, "a descriptor of 32 bytes is refused");
	result_small = zbl_uefi_runtime_plan(small.bytes, small.size, 44U, copies_small, sizeof(copies_small), WINDOW_1G, &count_small, &copied_small, &needed_small);
	expect(result_small == ZBL_UEFI_RUNTIME_DESCRIPTOR_SIZE, "a descriptor of 44 bytes is refused");
	result_small = zbl_uefi_runtime_plan(small.bytes, small.size, ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES + 8U, copies_small, sizeof(copies_small), WINDOW_1G, &count_small, &copied_small, &needed_small);
	expect(result_small == ZBL_UEFI_RUNTIME_DESCRIPTOR_SIZE, "a descriptor over the copy is refused");

	/* A trailing partial descriptor is ignored. */
	result_small = zbl_uefi_runtime_plan(small.bytes, small.size - 8U, 48U, copies_small, sizeof(copies_small), WINDOW_1G, &count_small, &copied_small, &needed_small);
	expect(result_small == ZBL_UEFI_RUNTIME_OK && count_small == 5U, "a partial last descriptor is not read");
}

/* Keeps the offset of ranges that touch in physical memory. */
static void
test_adjacent_ranges(void)
{
	static struct map map;
	static uint8_t copies[ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES];
	enum zbl_uefi_runtime_result result;
	EFI_MEMORY_DESCRIPTOR *previous;
	EFI_MEMORY_DESCRIPTOR *current;
	uint64_t needed;
	UINTN copied;
	uint32_t count;
	uint32_t index;

	/*
	 * Code and data of one image touch, a gap of boot memory follows, then
	 * two more ranges touch.  Memory without the runtime attribute between
	 * runtime ranges does not take window space.
	 */
	map_start(&map, 48U);
	map_add_runtime(&map, TYPE_RT_CODE, 0x6e000000ULL, 3U * MIB);
	map_add_runtime(&map, TYPE_RT_DATA, 0x6e300000ULL, 5U * MIB);
	map_add(&map, TYPE_CONVENTIONAL, 0x6e800000ULL, 8U * MIB, 0xfULL);
	map_add_runtime(&map, TYPE_RT_DATA, 0x6f000000ULL, 1U * MIB);
	map_add_runtime(&map, TYPE_MMIO, 0x6f100000ULL, 2U * MIB);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, map.stride, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_OK && count == 4U, "adjacent ranges plan");

	/* Ranges that touch in physical memory touch in the window, so they share one offset. */
	for (index = 1; index < count; index++) {
		previous = copy_at(copies, 48U, index - 1U);
		current = copy_at(copies, 48U, index);
		if (previous->PhysicalStart + previous->NumberOfPages * 4096ULL != current->PhysicalStart)
			continue;
		expect(current->VirtualStart - current->PhysicalStart ==
		    previous->VirtualStart - previous->PhysicalStart,
		    "touching ranges keep the same virtual-minus-physical offset");
	}
	expect(copy_at(copies, 48U, 2)->VirtualStart == ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + 8U * MIB,
	    "a gap between runtime ranges takes no window space");

	/* Every virtual range lies in the window, page aligned, and does not overlap the last. */
	for (index = 0; index < count; index++) {
		current = copy_at(copies, 48U, index);
		expect((current->VirtualStart & 4095U) == 0U, "virtual start is page aligned");
		expect(current->VirtualStart >= ZBL6_UEFI_RUNTIME_VIRTUAL_BASE &&
		    current->VirtualStart + current->NumberOfPages * 4096ULL <=
		    ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + WINDOW_1G, "virtual range lies in the window");
		if (index > 0U) {
			previous = copy_at(copies, 48U, index - 1U);
			expect(previous->VirtualStart + previous->NumberOfPages * 4096ULL <= current->VirtualStart,
			    "virtual ranges do not overlap");
		}
	}
}

/* Refuses calls with nowhere to answer or no map. */
static void
test_bad_arguments(void)
{
	static struct map map;
	static uint8_t copies[ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES];
	enum zbl_uefi_runtime_result result;
	uint64_t needed;
	UINTN copied;
	uint32_t count;

	build_ovmf(&map, 48U);
	result = zbl_uefi_runtime_plan(map.bytes, map.size, 48U, copies, sizeof(copies), WINDOW_1G, NULL, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_ARGUMENT, "no count is refused");
	result = zbl_uefi_runtime_plan(map.bytes, map.size, 48U, copies, sizeof(copies), WINDOW_1G, &count, NULL, &needed);
	expect(result == ZBL_UEFI_RUNTIME_ARGUMENT, "no copied size is refused");
	result = zbl_uefi_runtime_plan(map.bytes, map.size, 48U, copies, sizeof(copies), WINDOW_1G, &count, &copied, NULL);
	expect(result == ZBL_UEFI_RUNTIME_ARGUMENT, "no needed size is refused");
	result = zbl_uefi_runtime_plan(NULL, map.size, 48U, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_ARGUMENT, "no map is refused");
	result = zbl_uefi_runtime_plan(map.bytes + 1U, map.size, 48U, copies, sizeof(copies), WINDOW_1G, &count, &copied, &needed);
	expect(result == ZBL_UEFI_RUNTIME_ARGUMENT, "an unaligned map is refused");
}

/* Writes the loader's explanation of each reason. */
static void
test_message(void)
{
	char text[128];
	char small[16];
	UINTN length;

	/* A window too small names the need and the window. */
	length = zbl_uefi_runtime_message(ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_WINDOW, 293U), WINDOW_64M, text, sizeof(text));
	expect(strcmp(text, "loader: UEFI runtime: the window is too small, needs 293 MiB, window 64 MiB\n") == 0, "window message names both sizes");
	expect(length == strlen(text), "the message length is returned");

	/* The other reasons name themselves. */
	zbl_uefi_runtime_message(ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_COPY, 0), WINDOW_1G, text, sizeof(text));
	expect(strstr(text, "copy is too small") != NULL, "copy message");
	zbl_uefi_runtime_message(ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_NO_RANGES, 0), WINDOW_1G, text, sizeof(text));
	expect(strstr(text, "no ranges") != NULL, "no ranges message");
	zbl_uefi_runtime_message(ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_REFUSED, 2U), WINDOW_1G, text, sizeof(text));
	expect(strstr(text, "was refused, status 2") != NULL, "refused message carries the status");

	/* A buffer too small is truncated and terminated. */
	length = zbl_uefi_runtime_message(ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_WINDOW, 293U), WINDOW_64M, small, sizeof(small));
	expect(length == sizeof(small) - 1U && small[sizeof(small) - 1U] == 0, "a short buffer is cut and terminated");
	expect(zbl_uefi_runtime_message(0, WINDOW_1G, NULL, 0) == 0, "no buffer writes nothing");

	/* The status packs the reason and its detail without mixing them. */
	expect(ZBL6_UEFI_RUNTIME_STATUS_CODE(ZBL6_UEFI_RUNTIME_STATUS_MAKE(3U, 293U)) == 3U, "status code");
	expect(ZBL6_UEFI_RUNTIME_STATUS_DETAIL(ZBL6_UEFI_RUNTIME_STATUS_MAKE(3U, 293U)) == 293U, "status detail");
	expect(ZBL6_UEFI_RUNTIME_STATUS_DETAIL(ZBL6_UEFI_RUNTIME_STATUS_MAKE(3U, 0xffffffffU)) == 0xffffffU, "detail is held to 24 bits");
}
