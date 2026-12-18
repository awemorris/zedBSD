/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for bootloader/uefi/runtime-pages.c: the temporary page table
 * the UEFI loader calls SetVirtualAddressMap on.  The loader runs on an
 * identity map, so a page's address is the pointer to it; the tests use the
 * host's own pointers the same way and read the table back with a software
 * page walk.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/uefi-runtime-pages-host-test.c bootloader/uefi/runtime-map.c \
 *     bootloader/uefi/runtime-pages.c \
 *     -o build/uefi-runtime-pages-host-test && \
 *     ./build/uefi-runtime-pages-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bootloader/uefi/runtime-map.h"
#include "bootloader/uefi/runtime-pages.h"

/* The sizes used below. */
#define MIB		0x100000ULL
#define PAGES(bytes)	((bytes) / 4096ULL)

/* The UEFI memory types the maps use. */
#define TYPE_RT_CODE	5U
#define TYPE_RT_DATA	6U
#define TYPE_CONVENTIONAL 7U
#define TYPE_MMIO	11U

/* The entry bits the tests look for. */
#define BIT_PRESENT	0x001ULL
#define BIT_WRITE	0x002ULL
#define BIT_PWT		0x008ULL
#define BIT_PCD		0x010ULL
#define BIT_LARGE	0x080ULL
#define BIT_GLOBAL	0x100ULL
#define BIT_NX		(1ULL << 63)

/* What the firmware reports for ordinary memory: write-back, with the runtime attribute. */
#define ATTRIBUTE_WB	0x0fULL

/* The firmware's CR3 bits below the address: write-through, cache-disable and a PCID. */
#define FIRMWARE_CR3_LOW 0x01bULL

/* A map under construction: raw descriptors of one size. */
struct map {
	uint8_t bytes[16384] __attribute__((aligned(8)));
	size_t size;
	size_t stride;
};

/* The runtime descriptors of a plan, ready for the page builder. */
struct plan {
	uint8_t copies[ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES] __attribute__((aligned(8)));
	UINTN copied;
	size_t stride;
	uint64_t needed;
	uint32_t count;
};

/* The firmware's page tables as the tests fake them. */
struct firmware {
	uint64_t *pml4;
	uint64_t *pdpt;
	uint64_t pml4_before[512];
};

static void expect(int condition, const char *what);
static void *page_alloc(size_t pages);
static void map_start(struct map *map, size_t stride);
static void map_add(struct map *map, uint32_t type, uint64_t physical, uint64_t length, uint64_t attribute);
static void build_ovmf(struct map *map, size_t stride);
static void build_intel(struct map *map, size_t stride);
static void make_plan(struct plan *plan, const struct map *map);
static void firmware_make(struct firmware *firmware, int with_window_pdpt);
static void pool_make(struct zbl_page_pool *pool, uint32_t pages);
static int walk(uint64_t cr3, uint64_t virtual_address, uint64_t *physical, uint64_t *leaf);
static int walk_all(uint64_t cr3, const struct plan *plan, uint64_t *wrong);
static void test_translation(void);
static void test_firmware_untouched(void);
static void test_entry_flags(void);
static void test_no_forbidden_bits(void);
static void test_window_slot(void);
static void test_edk2_identity_map(void);
static void test_pool_size(void);
static void test_la57(void);
static void test_cr3_bits(void);
static void test_bad_arguments(void);
static void test_pool_is_cleared(void);
static void test_messages(void);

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
	test_translation();
	test_firmware_untouched();
	test_entry_flags();
	test_no_forbidden_bits();
	test_window_slot();
	test_edk2_identity_map();
	test_pool_size();
	test_la57();
	test_cr3_bits();
	test_bad_arguments();
	test_pool_is_cleared();
	test_messages();

	/* Reports a failed check. */
	if (failures != 0) {
		printf("uefi-runtime-pages-host-test: %d FAILED\n", failures);
		return EXIT_FAILURE;
	}

	/* Succeeded: every check passed. */
	printf("uefi-runtime-pages-host-test: PASS\n");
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

/* Allocates 4 KiB-aligned pages, filled with ones so an uncleared page shows. */
static void *
page_alloc(
	size_t pages)
{
	void *memory;

	/* Takes aligned memory and fills it with a pattern whose entries read as present. */
	memory = aligned_alloc(4096U, pages * 4096U);
	if (memory == NULL) {
		printf("out of memory\n");
		exit(EXIT_FAILURE);
	}
	memset(memory, 0xff, pages * 4096U);

	/* Succeeded: hands over the filled pages. */
	return memory;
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

/* Builds a map like a virtual machine's firmware: a few MiB of runtime code and data. */
static void
build_ovmf(
	struct map *map,
	size_t stride)
{
	map_start(map, stride);
	map_add(map, TYPE_CONVENTIONAL, 0x100000ULL, 0x7ff00000ULL, ATTRIBUTE_WB);
	map_add(map, TYPE_RT_CODE, 0x7f000000ULL, 2U * MIB, EFI_MEMORY_RUNTIME | ATTRIBUTE_WB);
	map_add(map, TYPE_RT_DATA, 0x7f200000ULL, 1U * MIB, EFI_MEMORY_RUNTIME | ATTRIBUTE_WB);
	map_add(map, TYPE_MMIO, 0xffc00000ULL, 4U * MIB, EFI_MEMORY_RUNTIME | 1U);
}

/*
 * Builds a map like an Intel client firmware: runtime code and data, the
 * 256 MiB PCIe configuration space, small device ranges and the flash, 297
 * MiB in all.  One range of the code is not marked write-back.
 */
static void
build_intel(
	struct map *map,
	size_t stride)
{
	map_start(map, stride);
	map_add(map, TYPE_CONVENTIONAL, 0x100000ULL, 0x7ff00000ULL, ATTRIBUTE_WB);
	map_add(map, TYPE_RT_CODE, 0x6e000000ULL, 8U * MIB, EFI_MEMORY_RUNTIME | ATTRIBUTE_WB);
	map_add(map, TYPE_RT_DATA, 0x6e800000ULL, 12U * MIB, EFI_MEMORY_RUNTIME | ATTRIBUTE_WB);
	map_add(map, TYPE_MMIO, 0xc0000000ULL, 256U * MIB, EFI_MEMORY_RUNTIME | 1U);
	map_add(map, TYPE_MMIO, 0xfe000000ULL, 4U * MIB, EFI_MEMORY_RUNTIME | 1U);
	map_add(map, TYPE_RT_DATA, 0xfec00000ULL, 1U * MIB, EFI_MEMORY_RUNTIME | 1U);
	map_add(map, TYPE_MMIO, 0xff000000ULL, 16U * MIB, EFI_MEMORY_RUNTIME | 1U);
}

/* Plans a map into runtime descriptors with their places in the window. */
static void
make_plan(
	struct plan *plan,
	const struct map *map)
{
	enum zbl_uefi_runtime_result result;

	/* Plans against the loader's window. */
	memset(plan, 0, sizeof(*plan));
	plan->stride = map->stride;
	result = zbl_uefi_runtime_plan(map->bytes,
				       map->size,
				       map->stride,
				       plan->copies,
				       sizeof(plan->copies),
				       ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE,
				       &plan->count,
				       &plan->copied,
				       &plan->needed);
	expect(result == ZBL_UEFI_RUNTIME_OK, "the test map plans");
}

/*
 * Fakes the firmware's top-level table: four entries for low memory, which
 * the builder copies and never follows, and optionally a third level in
 * slot 511 with entries on both sides of the window's slot.
 */
static void
firmware_make(
	struct firmware *firmware,
	int with_window_pdpt)
{
	unsigned index;

	/* Starts both tables empty. */
	firmware->pml4 = page_alloc(1U);
	memset(firmware->pml4, 0, 4096U);
	firmware->pdpt = NULL;

	/* Maps low memory the way a firmware's identity map does. */
	for (index = 0; index < 4U; index++)
		firmware->pml4[index] = 0x1000ULL * (index + 1U) | BIT_PRESENT | BIT_WRITE;

	/* Gives slot 511 a third level that uses other slots than the window's. */
	if (with_window_pdpt) {
		firmware->pdpt = page_alloc(1U);
		memset(firmware->pdpt, 0, 4096U);
		firmware->pdpt[0] = 0xabc000ULL | BIT_PRESENT | BIT_WRITE;
		firmware->pdpt[505] = 0xdef000ULL | BIT_PRESENT | BIT_WRITE;
		firmware->pdpt[511] = 0x123000ULL | BIT_PRESENT | BIT_WRITE;
		firmware->pml4[511] = (uint64_t)(uintptr_t)firmware->pdpt | BIT_PRESENT | BIT_WRITE;
	}

	/* Keeps a copy to show the firmware's table is never written. */
	memcpy(firmware->pml4_before, firmware->pml4, 4096U);
}

/* Makes a pool of pages filled with ones. */
static void
pool_make(
	struct zbl_page_pool *pool,
	uint32_t pages)
{
	pool->base = page_alloc(pages);
	pool->pages = pages;
	pool->used = 0;
}

/*
 * Walks a virtual address through the four levels the way the processor
 * does, returning whether it is mapped, the physical address, and the
 * leaf entry.
 */
static int
walk(
	uint64_t cr3,
	uint64_t virtual_address,
	uint64_t *physical,
	uint64_t *leaf)
{
	const uint64_t *table;
	uint64_t entry;
	unsigned shift;

	/* Starts at the top level and descends. */
	table = (const uint64_t *)(uintptr_t)(cr3 & 0x000ffffffffff000ULL);
	for (shift = 39; shift >= 12U; shift -= 9U) {
		entry = table[(virtual_address >> shift) & 0x1ffU];

		/* An entry that is not present ends the walk. */
		if ((entry & BIT_PRESENT) == 0)
			return 0;

		/* A 1 GiB or 2 MiB page ends the walk early. */
		if ((shift == 30U || shift == 21U) && (entry & BIT_LARGE) != 0) {
			*physical = (entry & 0x000ffffffffff000ULL & ~((1ULL << shift) - 1U)) | (virtual_address & ((1ULL << shift) - 1U));
			*leaf = entry;
			return 1;
		}

		/* The last level holds the page. */
		if (shift == 12U) {
			*physical = (entry & 0x000ffffffffff000ULL) | (virtual_address & 0xfffULL);
			*leaf = entry;
			return 1;
		}

		/* Follows the entry to the next level. */
		table = (const uint64_t *)(uintptr_t)(entry & 0x000ffffffffff000ULL);
	}

	/* A walk that falls out of the loop found nothing. */
	return 0;
}

/*
 * Walks every page of every descriptor and counts those that do not reach
 * the physical page the descriptor names; wrong gets the first such address.
 */
static int
walk_all(
	uint64_t cr3,
	const struct plan *plan,
	uint64_t *wrong)
{
	const EFI_MEMORY_DESCRIPTOR *descriptor;
	uint64_t physical;
	uint64_t leaf;
	uint64_t page;
	uint32_t index;
	int count;
	int mapped;

	/* Checks each page of each descriptor. */
	count = 0;
	*wrong = 0;
	for (index = 0; index < plan->count; index++) {
		descriptor = (const EFI_MEMORY_DESCRIPTOR *)(const void *)(plan->copies + (size_t)index * plan->stride);
		for (page = 0; page < descriptor->NumberOfPages; page++) {
			mapped = walk(cr3, descriptor->VirtualStart + page * 4096ULL, &physical, &leaf);
			if (!mapped || physical != descriptor->PhysicalStart + page * 4096ULL) {
				if (count == 0)
					*wrong = descriptor->VirtualStart + page * 4096ULL;
				count++;
			}
		}
	}

	/* Reports how many pages are wrong. */
	return count;
}

/* Checks every window address reaches its physical page, for both descriptor sizes. */
static void
test_translation(void)
{
	static struct map map;
	static struct plan plan;
	struct firmware firmware;
	struct zbl_page_pool pool;
	enum zbl_uefi_runtime_pages_result result;
	uint64_t new_cr3;
	uint64_t wrong;
	uint64_t physical;
	uint64_t leaf;
	size_t stride;
	int intel;
	int mapped;
	int bad;

	/* Builds the table for each map shape at each descriptor size. */
	for (intel = 0; intel < 2; intel++) {
		for (stride = 48U; stride <= 56U; stride += 8U) {
			if (intel)
				build_intel(&map, stride);
			else
				build_ovmf(&map, stride);
			make_plan(&plan, &map);
			firmware_make(&firmware, 0);
			pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
			result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4,
							      0,
							      plan.copies,
							      plan.copied,
							      plan.stride,
							      &pool,
							      &new_cr3);
			expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "the table builds");

			/* Every page of every runtime range reaches its physical page. */
			bad = walk_all(new_cr3, &plan, &wrong);
			expect(bad == 0, "every window page reaches its physical page");

			/* The page just past the last range is not mapped. */
			mapped = walk(new_cr3, ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + plan.needed, &physical, &leaf);
			expect(!mapped, "the page past the last range is not mapped");

			/* The page just before the window is not mapped. */
			mapped = walk(new_cr3, ZBL6_UEFI_RUNTIME_VIRTUAL_BASE - 4096ULL, &physical, &leaf);
			expect(!mapped, "the page before the window is not mapped");

			free(firmware.pml4);
			free(pool.base);
		}
	}

	/* The Intel-like table uses the top, third and second levels and one page table for every 2 MiB. */
	build_intel(&map, 48U);
	make_plan(&plan, &map);
	firmware_make(&firmware, 0);
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "the Intel-like table builds");
	expect(pool.used == 3U + 149U, "297 MiB takes three pages and 149 page tables");
	free(firmware.pml4);
	free(pool.base);
}

/* Checks the firmware's top level is read and never written. */
static void
test_firmware_untouched(void)
{
	static struct map map;
	static struct plan plan;
	struct firmware firmware;
	struct zbl_page_pool pool;
	enum zbl_uefi_runtime_pages_result result;
	uint64_t new_cr3;
	uint64_t *copy;
	const uint64_t *copy_pdpt;
	uint64_t pdpt_before[512];
	unsigned index;
	int same;

	/* Builds with a firmware that has a third level in slot 511. */
	build_intel(&map, 48U);
	make_plan(&plan, &map);
	firmware_make(&firmware, 1);
	memcpy(pdpt_before, firmware.pdpt, 4096U);
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "the table builds beside a firmware third level");

	/* The firmware's top level and third level are as they were. */
	expect(memcmp(firmware.pml4, firmware.pml4_before, 4096U) == 0, "the firmware's top level is unchanged");
	expect(memcmp(firmware.pdpt, pdpt_before, 4096U) == 0, "the firmware's third level is unchanged");

	/* The copy keeps every entry but the window's. */
	copy = (uint64_t *)(uintptr_t)(new_cr3 & ~0xfffULL);
	same = 1;
	for (index = 0; index < 511U; index++) {
		if (copy[index] != firmware.pml4[index])
			same = 0;
	}
	expect(same, "the copy keeps the firmware's entries 0 to 510");
	expect(copy != firmware.pml4, "the table is a copy, not the firmware's page");
	expect(copy[511] != firmware.pml4[511], "the window's top-level entry is the copy's own");

	/* The copy's third level keeps the firmware's entries and adds the window's. */
	copy_pdpt = (const uint64_t *)(uintptr_t)(copy[511] & 0x000ffffffffff000ULL);
	expect(copy_pdpt != firmware.pdpt, "the third level is a copy");
	expect(copy_pdpt[0] == firmware.pdpt[0], "the third level keeps entry 0");
	expect(copy_pdpt[505] == firmware.pdpt[505], "the third level keeps entry 505");
	expect(copy_pdpt[511] == firmware.pdpt[511], "the third level keeps entry 511");
	expect((copy_pdpt[506] & BIT_PRESENT) != 0, "the third level maps the window's slot");

	free(firmware.pml4);
	free(firmware.pdpt);
	free(pool.base);
}

/* Checks device memory and memory that is not write-back is mapped uncached, and the rest is cached. */
static void
test_entry_flags(void)
{
	static struct map map;
	static struct plan plan;
	struct firmware firmware;
	struct zbl_page_pool pool;
	enum zbl_uefi_runtime_pages_result result;
	uint64_t new_cr3;
	uint64_t physical;
	uint64_t leaf;
	uint64_t base;
	const uint64_t *top;
	const uint64_t *third;
	const uint64_t *directory;
	int mapped;

	/* Builds a map of write-back code, an uncached data range, device memory and an I/O port range. */
	map_start(&map, 48U);
	map_add(&map, TYPE_RT_CODE, 0x6e000000ULL, 2U * MIB, EFI_MEMORY_RUNTIME | ATTRIBUTE_WB);
	map_add(&map, TYPE_RT_DATA, 0x6e200000ULL, 2U * MIB, EFI_MEMORY_RUNTIME | 1U);
	map_add(&map, TYPE_MMIO, 0xc0000000ULL, 2U * MIB, EFI_MEMORY_RUNTIME | ATTRIBUTE_WB);
	map_add(&map, 12U, 0x0ULL, 2U * MIB, EFI_MEMORY_RUNTIME | ATTRIBUTE_WB);
	make_plan(&plan, &map);
	firmware_make(&firmware, 0);
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "the flag map builds");

	/* Write-back memory is present, writable and cached. */
	base = ZBL6_UEFI_RUNTIME_VIRTUAL_BASE;
	mapped = walk(new_cr3, base, &physical, &leaf);
	expect(mapped, "write-back code is mapped");
	expect((leaf & (BIT_PRESENT | BIT_WRITE)) == (BIT_PRESENT | BIT_WRITE), "write-back code is present and writable");
	expect((leaf & (BIT_PWT | BIT_PCD)) == 0, "write-back code is cached");
	expect((leaf & 0xfffULL) == (BIT_PRESENT | BIT_WRITE), "write-back code has no other flag");

	/* Memory the firmware does not mark write-back is uncached. */
	mapped = walk(new_cr3, base + 2U * MIB, &physical, &leaf);
	expect(mapped && (leaf & (BIT_PWT | BIT_PCD)) == (BIT_PWT | BIT_PCD), "memory without the write-back attribute is uncached");

	/* Device memory is uncached even when the firmware calls it write-back. */
	mapped = walk(new_cr3, base + 4U * MIB, &physical, &leaf);
	expect(mapped && (leaf & (BIT_PWT | BIT_PCD)) == (BIT_PWT | BIT_PCD), "memory-mapped I/O is uncached");
	expect((leaf & 0xfffULL) == (BIT_PRESENT | BIT_WRITE | BIT_PWT | BIT_PCD), "memory-mapped I/O has no other flag");

	/* An I/O port range is uncached too. */
	mapped = walk(new_cr3, base + 6U * MIB, &physical, &leaf);
	expect(mapped && (leaf & (BIT_PWT | BIT_PCD)) == (BIT_PWT | BIT_PCD), "memory-mapped port space is uncached");

	/* Cache bits are set on the page entries and nowhere else. */
	top = (const uint64_t *)(uintptr_t)(new_cr3 & ~0xfffULL);
	third = (const uint64_t *)(uintptr_t)(top[511] & 0x000ffffffffff000ULL);
	directory = (const uint64_t *)(uintptr_t)(third[506] & 0x000ffffffffff000ULL);
	expect((top[511] & (BIT_PWT | BIT_PCD)) == 0, "the top-level entry is cached");
	expect((third[506] & (BIT_PWT | BIT_PCD)) == 0, "the third-level entry is cached");
	expect((directory[0] & (BIT_PWT | BIT_PCD)) == 0, "the directory entry is cached");

	free(firmware.pml4);
	free(pool.base);
}

/* Checks no entry the builder made carries no-execute or global. */
static void
test_no_forbidden_bits(void)
{
	static struct map map;
	static struct plan plan;
	struct firmware firmware;
	struct zbl_page_pool pool;
	enum zbl_uefi_runtime_pages_result result;
	uint64_t new_cr3;
	const uint64_t *table;
	unsigned page;
	unsigned index;
	int nx;
	int global;
	int present;

	/* Builds the largest realistic table. */
	build_intel(&map, 56U);
	make_plan(&plan, &map);
	firmware_make(&firmware, 1);
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "the table builds for the bit scan");

	/* Scans every entry of every page the builder took. */
	nx = 0;
	global = 0;
	present = 0;
	for (page = 0; page < pool.used; page++) {
		table = (const uint64_t *)(const void *)(pool.base + (size_t)page * 4096U);
		for (index = 0; index < 512U; index++) {
			if ((table[index] & BIT_PRESENT) == 0)
				continue;
			present++;
			if ((table[index] & BIT_NX) != 0)
				nx++;
			if ((table[index] & BIT_GLOBAL) != 0)
				global++;
		}
	}
	expect(present > 0, "the scan found entries");
	expect(nx == 0, "no entry has the no-execute bit");
	expect(global == 0, "no entry has the global bit");

	free(firmware.pml4);
	free(firmware.pdpt);
	free(pool.base);
}

/*
 * Checks the window's slot: a firmware third level that leaves it free is
 * kept, and one that uses it is overwritten in the copy only.
 */
static void
test_window_slot(void)
{
	static struct map map;
	static struct plan plan;
	struct firmware firmware;
	struct zbl_page_pool pool;
	enum zbl_uefi_runtime_pages_result result;
	const uint64_t *new_pml4;
	const uint64_t *new_pdpt;
	uint64_t new_cr3;
	uint64_t wrong;
	uint64_t used_entry;
	uint64_t pdpt_before[512];
	int bad;

	/* A firmware that already maps the window's third-level slot is accepted. */
	build_ovmf(&map, 48U);
	make_plan(&plan, &map);
	firmware_make(&firmware, 1);
	used_entry = 0x777000ULL | BIT_PRESENT | BIT_WRITE;
	firmware.pdpt[506] = used_entry;
	memcpy(pdpt_before, firmware.pdpt, sizeof(pdpt_before));
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "a firmware that uses the window's slot is accepted");
	if (result == ZBL_UEFI_RUNTIME_PAGES_OK) {
		/* The copy's slot reaches the window, and the other slots are the firmware's. */
		new_pml4 = (const uint64_t *)(uintptr_t)(new_cr3 & 0x000ffffffffff000ULL);
		new_pdpt = (const uint64_t *)(uintptr_t)(new_pml4[511] & 0x000ffffffffff000ULL);
		expect(new_pdpt != firmware.pdpt, "the copy has its own third level");
		expect(new_pdpt[506] != used_entry, "the copy's slot is not the firmware's entry");
		expect(new_pdpt[0] == pdpt_before[0] && new_pdpt[505] == pdpt_before[505] && new_pdpt[511] == pdpt_before[511], "the copy keeps the firmware's other slots");
		bad = walk_all(new_cr3, &plan, &wrong);
		expect(bad == 0, "every window page reaches its physical page when the slot was in use");

		/* The firmware's own tables are not written. */
		expect(memcmp(firmware.pml4, firmware.pml4_before, 4096U) == 0, "the firmware's top level is untouched when the slot was in use");
		expect(memcmp(firmware.pdpt, pdpt_before, sizeof(pdpt_before)) == 0, "the firmware's third level is untouched when the slot was in use");
	}
	free(firmware.pdpt);
	free(firmware.pml4);
	free(pool.base);

	/* A firmware with a third level that leaves the slot free is kept. */
	firmware_make(&firmware, 1);
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "a firmware third level that leaves the slot free is accepted");
	free(firmware.pdpt);
	free(firmware.pml4);
	free(pool.base);
}

/*
 * Checks a firmware that maps every physical address like EDK2's page table
 * code does on a processor with 48 physical address bits: all 512 top-level
 * slots hold a third level of 1 GiB pages, so the window's slot is in use.
 */
static void
test_edk2_identity_map(void)
{
	static struct map map;
	static struct plan plan;
	struct zbl_page_pool pool;
	enum zbl_uefi_runtime_pages_result result;
	uint64_t *pml4;
	uint64_t *pdpt[512];
	uint64_t pdpt_506_before;
	uint64_t pml4_before[512];
	uint64_t new_cr3;
	uint64_t wrong;
	uint64_t physical;
	uint64_t leaf;
	uint64_t address;
	const uint64_t *new_pml4;
	unsigned slot;
	unsigned index;
	int mapped;
	int bad;

	/* Builds the identity map of 2^48 bytes out of 1 GiB pages. */
	pml4 = page_alloc(1U);
	memset(pml4, 0, 4096U);
	address = 0;
	for (slot = 0; slot < 512U; slot++) {
		pdpt[slot] = page_alloc(1U);
		for (index = 0; index < 512U; index++) {
			pdpt[slot][index] = address | BIT_PRESENT | BIT_WRITE | BIT_LARGE;
			address += 0x40000000ULL;
		}
		pml4[slot] = (uint64_t)(uintptr_t)pdpt[slot] | BIT_PRESENT | BIT_WRITE;
	}
	memcpy(pml4_before, pml4, sizeof(pml4_before));
	pdpt_506_before = pdpt[511][506];

	/* Plans and builds the temporary table on it. */
	build_intel(&map, 48U);
	make_plan(&plan, &map);
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "a 48-bit identity map that fills the window's slot is accepted");

	/* Checks the window, the firmware's memory and the firmware's tables. */
	if (result == ZBL_UEFI_RUNTIME_PAGES_OK) {
		bad = walk_all(new_cr3, &plan, &wrong);
		expect(bad == 0, "every window page reaches its physical page on a 48-bit map");
		mapped = walk(new_cr3, 0x100000000ULL, &physical, &leaf);
		expect(mapped && physical == 0x100000000ULL, "low memory still reads on a 48-bit map");
		mapped = walk(new_cr3, 0x7fff00000000ULL, &physical, &leaf);
		expect(mapped && physical == 0x7fff00000000ULL, "memory high in the lower half still reads on a 48-bit map");
		new_pml4 = (const uint64_t *)(uintptr_t)(new_cr3 & 0x000ffffffffff000ULL);
		expect(memcmp(new_pml4, pml4_before, 511U * sizeof(uint64_t)) == 0, "the copy keeps the firmware's other top-level slots");
		expect(memcmp(pml4, pml4_before, sizeof(pml4_before)) == 0, "the firmware's top level is untouched on a 48-bit map");
		expect(pdpt[511][506] == pdpt_506_before, "the firmware's slot is untouched on a 48-bit map");
	}

	/* Frees the tables. */
	for (slot = 0; slot < 512U; slot++)
		free(pdpt[slot]);
	free(pml4);
	free(pool.base);
}

/* Checks a pool one page short is refused and one of exactly the size is enough. */
static void
test_pool_size(void)
{
	static struct map map;
	static struct plan plan;
	struct firmware firmware;
	struct zbl_page_pool pool;
	struct zbl_page_pool measured;
	enum zbl_uefi_runtime_pages_result result;
	uint64_t new_cr3;
	uint32_t needed;

	/* Measures the pages the Intel-like map takes. */
	build_intel(&map, 48U);
	make_plan(&plan, &map);
	firmware_make(&firmware, 0);
	pool_make(&measured, ZBL_UEFI_RUNTIME_PAGES_MAX);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &measured, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "the measuring build succeeds");
	needed = measured.used;

	/* A pool of exactly that many pages is enough. */
	pool_make(&pool, needed);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "a pool of exactly the pages needed is enough");
	expect(pool.used == needed, "the exact pool is used up");
	free(pool.base);

	/* A pool one page short is refused. */
	pool_make(&pool, needed - 1U);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_POOL, "a pool one page short is refused");
	free(pool.base);

	/* A pool that holds only the top level and third level is refused. */
	pool_make(&pool, 2U);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_POOL, "a pool without a directory page is refused");
	free(pool.base);

	/* A pool with no page at all is refused. */
	pool_make(&pool, 1U);
	pool.pages = 0;
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_POOL, "an empty pool is refused");
	free(pool.base);

	/* The pool the loader allocates holds the largest table the window can need. */
	expect(ZBL_UEFI_RUNTIME_PAGES_MAX == 515U, "the loader's pool is 515 pages");

	free(firmware.pml4);
	free(measured.base);
}

/* Checks five-level paging is refused before anything is taken. */
static void
test_la57(void)
{
	static struct map map;
	static struct plan plan;
	struct firmware firmware;
	struct zbl_page_pool pool;
	enum zbl_uefi_runtime_pages_result result;
	uint64_t new_cr3;

	/* CR4 bit 12 is five-level paging. */
	build_ovmf(&map, 48U);
	make_plan(&plan, &map);
	firmware_make(&firmware, 0);
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0x1000ULL, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_LA57, "five-level paging is refused");
	expect(pool.used == 0, "a refused call takes no page");

	/* The other CR4 bits do not matter. */
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0xffffffffffffefffULL, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "the other CR4 bits are ignored");

	free(firmware.pml4);
	free(pool.base);
}

/* Checks the CR3 value keeps the firmware's low bits and points at the copy. */
static void
test_cr3_bits(void)
{
	static struct map map;
	static struct plan plan;
	struct firmware firmware;
	struct zbl_page_pool pool;
	enum zbl_uefi_runtime_pages_result result;
	uint64_t new_cr3;
	uint64_t firmware_cr3;

	/* Builds with a CR3 that carries cache and PCID bits. */
	build_ovmf(&map, 48U);
	make_plan(&plan, &map);
	firmware_make(&firmware, 0);
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
	firmware_cr3 = (uint64_t)(uintptr_t)firmware.pml4 | FIRMWARE_CR3_LOW;
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "the table builds with CR3 low bits");
	expect((new_cr3 & 0xfffULL) == FIRMWARE_CR3_LOW, "the new CR3 keeps the firmware's low bits");
	expect((new_cr3 & ~0xfffULL) == (uint64_t)(uintptr_t)pool.base, "the new CR3 points at the pool's first page");

	free(firmware.pml4);
	free(pool.base);
}

/* Checks calls that cannot be honoured are refused as arguments. */
static void
test_bad_arguments(void)
{
	static struct map map;
	static struct plan plan;
	struct firmware firmware;
	struct zbl_page_pool pool;
	struct zbl_page_pool misaligned;
	enum zbl_uefi_runtime_pages_result result;
	EFI_MEMORY_DESCRIPTOR *descriptor;
	uint64_t new_cr3;
	uint64_t firmware_cr3;

	/* Builds a good plan to damage. */
	build_ovmf(&map, 48U);
	make_plan(&plan, &map);
	firmware_make(&firmware, 0);
	firmware_cr3 = (uint64_t)(uintptr_t)firmware.pml4;
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);

	/* Missing pieces are refused. */
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, NULL, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "no descriptors is refused");
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, NULL, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "no pool is refused");
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &pool, NULL);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "nowhere to put the CR3 is refused");

	/* A descriptor size that is too small, ragged or not a multiple of eight is refused. */
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, 32U, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "a descriptor size under 40 is refused");
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, 52U, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "a descriptor size that is not a multiple of 8 is refused");
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied - 8U, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "a copy that is not whole descriptors is refused");

	/* A pool whose pages are not aligned is refused. */
	misaligned = pool;
	misaligned.base = pool.base + 8U;
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &misaligned, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "a misaligned pool is refused");
	expect(misaligned.used == 0, "a misaligned pool is refused before any page is taken");

	/* A virtual address outside the window is refused. */
	descriptor = (EFI_MEMORY_DESCRIPTOR *)(void *)plan.copies;
	descriptor->VirtualStart = ZBL6_UEFI_RUNTIME_VIRTUAL_BASE - 4096ULL;
	pool.used = 0;
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "a range below the window is refused");

	/* A range that ends past the window is refused. */
	make_plan(&plan, &map);
	descriptor = (EFI_MEMORY_DESCRIPTOR *)(void *)plan.copies;
	descriptor->VirtualStart = ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE - 4096ULL;
	pool.used = 0;
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "a range past the window is refused");

	/* A virtual address that is not on a page is refused. */
	make_plan(&plan, &map);
	descriptor = (EFI_MEMORY_DESCRIPTOR *)(void *)plan.copies;
	descriptor->VirtualStart += 8U;
	pool.used = 0;
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "an unaligned virtual address is refused");

	/* A physical address that is not on a page is refused. */
	make_plan(&plan, &map);
	descriptor = (EFI_MEMORY_DESCRIPTOR *)(void *)plan.copies;
	descriptor->PhysicalStart += 8U;
	pool.used = 0;
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "an unaligned physical address is refused");

	/* A physical address beyond the 52 bits an entry holds is refused. */
	make_plan(&plan, &map);
	descriptor = (EFI_MEMORY_DESCRIPTOR *)(void *)plan.copies;
	descriptor->PhysicalStart = 1ULL << 52;
	pool.used = 0;
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "a physical address past 52 bits is refused");

	/* A range that ends past the 52 bits is refused. */
	make_plan(&plan, &map);
	descriptor = (EFI_MEMORY_DESCRIPTOR *)(void *)plan.copies;
	descriptor->PhysicalStart = (1ULL << 52) - 4096ULL;
	pool.used = 0;
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "a range that leaves 52 bits is refused");

	/* An empty range is refused. */
	make_plan(&plan, &map);
	descriptor = (EFI_MEMORY_DESCRIPTOR *)(void *)plan.copies;
	descriptor->NumberOfPages = 0;
	pool.used = 0;
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "an empty range is refused");

	/* Two ranges that claim the same page of the window are refused. */
	make_plan(&plan, &map);
	descriptor = (EFI_MEMORY_DESCRIPTOR *)(void *)(plan.copies + plan.stride);
	descriptor->VirtualStart = ZBL6_UEFI_RUNTIME_VIRTUAL_BASE;
	pool.used = 0;
	result = zbl_uefi_runtime_pages_build(firmware_cr3, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_ARGUMENT, "overlapping ranges are refused");

	free(firmware.pml4);
	free(pool.base);
}

/* Checks pages the pool held dirty are cleared before use, so no stray entry is present. */
static void
test_pool_is_cleared(void)
{
	static struct map map;
	static struct plan plan;
	struct firmware firmware;
	struct zbl_page_pool pool;
	enum zbl_uefi_runtime_pages_result result;
	uint64_t new_cr3;
	uint64_t physical;
	uint64_t leaf;
	int mapped;

	/* Builds on a pool full of ones with a firmware that has no third level in slot 511. */
	build_ovmf(&map, 48U);
	make_plan(&plan, &map);
	firmware_make(&firmware, 0);
	pool_make(&pool, ZBL_UEFI_RUNTIME_PAGES_MAX);
	result = zbl_uefi_runtime_pages_build((uint64_t)(uintptr_t)firmware.pml4, 0, plan.copies, plan.copied, plan.stride, &pool, &new_cr3);
	expect(result == ZBL_UEFI_RUNTIME_PAGES_OK, "the table builds on a dirty pool");

	/* Addresses in the window's slot that no range owns are not mapped. */
	mapped = walk(new_cr3, ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + 8U * MIB, &physical, &leaf);
	expect(!mapped, "an address past the ranges but in the window is not mapped");
	mapped = walk(new_cr3, ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + 0x3fffe000ULL, &physical, &leaf);
	expect(!mapped, "an address at the end of the window is not mapped");

	/* The unused slots of the top level are empty, though the pool was dirty. */
	expect(((uint64_t *)(uintptr_t)(new_cr3 & ~0xfffULL))[200] == 0, "an unused top-level slot is empty");

	free(firmware.pml4);
	free(pool.base);
}

/* Checks the console line for the two statuses the temporary table adds. */
static void
test_messages(void)
{
	char text[128];
	UINTN length;

	/* A table that could not be built names the build result. */
	length = zbl_uefi_runtime_message(ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_PAGE_TABLE, ZBL_UEFI_RUNTIME_PAGES_POOL),
					  ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE,
					  text,
					  sizeof(text));
	expect(strcmp(text, "loader: UEFI runtime: the page table is not built, reason 2\n") == 0, "the page table line names the reason");
	expect(length == strlen(text), "the page table line's length is returned");

	/* The parameter that turns the move off is named. */
	length = zbl_uefi_runtime_message(ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_DISABLED, 0),
					  ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE,
					  text,
					  sizeof(text));
	expect(strstr(text, "uefi-runtime=off") != NULL, "the disabled line names the parameter");

	/* The two new codes are the ones the screen counts blocks for. */
	expect(ZBL6_UEFI_RUNTIME_STATUS_PAGE_TABLE == 8U, "the page table code is 8");
	expect(ZBL6_UEFI_RUNTIME_STATUS_DISABLED == 9U, "the disabled code is 9");
}
