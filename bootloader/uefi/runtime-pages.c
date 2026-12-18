/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The temporary page table the loader calls SetVirtualAddressMap on.
 *
 * The firmware runs its SetVirtualAddressMap with the page table it left
 * the loader, which maps memory one to one and nothing at the addresses the
 * runtime ranges are about to get.  Some firmware touches the new addresses
 * while it is still converting its pointers, so the table built here is a
 * copy of the firmware's top level with the runtime window added: the old
 * addresses and the new ones both read.  The firmware's own tables are
 * never written; EDK2 may keep them read-only.
 *
 * Procedure referenced: Linux 7.2 arch/x86/platform/efi/efi_64.c
 * (efi_map_region) and arch/x86/platform/efi/efi.c
 * (__efi_enter_virtual_mode), which map every runtime range at its physical
 * and at its new address in a page table of their own before the one call
 * to SetVirtualAddressMap.
 *
 * Entries never carry the no-execute or the global bit: a firmware that
 * runs without EFER.NXE treats the first as a reserved bit, and the second
 * would keep the window in the TLB after the loader returns to the firmware's
 * table.
 */

#include "runtime-pages.h"

/* The number of entries in one level of the page table, and its page size. */
#define ZBL_PAGES_ENTRIES		512U
#define ZBL_PAGES_PAGE_SIZE		4096ULL

/* The entry bits: present, writable, write-through and cache-disable. */
#define ZBL_PAGES_PRESENT		0x001ULL
#define ZBL_PAGES_WRITE			0x002ULL
#define ZBL_PAGES_WRITE_THROUGH		0x008ULL
#define ZBL_PAGES_CACHE_DISABLE		0x010ULL

/* The bits of an entry that hold the address of the page it names (up to 52 bits). */
#define ZBL_PAGES_ADDRESS_MASK		0x000ffffffffff000ULL

/* CR3 holds the top level's address above bit 11 and cache and PCID bits below it. */
#define ZBL_PAGES_CR3_LOW_MASK		0x0000000000000fffULL

/* CR4 bit 12: five-level paging, which the loader's tables do not handle. */
#define ZBL_PAGES_CR4_LA57		0x0000000000001000ULL

/* Where the window starts: its top-level, third-level and second-level indexes, and its size. */
#define ZBL_PAGES_WINDOW_PML4_INDEX	((ZBL6_UEFI_RUNTIME_VIRTUAL_BASE >> 39) & 0x1ffU)
#define ZBL_PAGES_WINDOW_PDPT_INDEX	((ZBL6_UEFI_RUNTIME_VIRTUAL_BASE >> 30) & 0x1ffU)
#define ZBL_PAGES_PD_SPAN_SHIFT		21U

/* The window must fit the one page directory the table gives it, 1 GiB. */
_Static_assert(ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE <= 0x40000000ULL, "runtime window is one PDPT slot");
_Static_assert((ZBL6_UEFI_RUNTIME_VIRTUAL_BASE & 0x3fffffffULL) == 0, "runtime window starts on a 1 GiB boundary");

static uint64_t *take_page(struct zbl_page_pool *pool);
static enum zbl_uefi_runtime_pages_result map_descriptor(struct zbl_page_pool *pool, uint64_t *page_directory, const EFI_MEMORY_DESCRIPTOR *descriptor);

/*
 * Builds a page table that reads the firmware's memory and the runtime window.
 *
 * firmware_cr3 and cr4 are the firmware's registers, copies holds
 * copied_bytes of runtime descriptors of descriptor_size bytes whose
 * VirtualStart is their place in the window, and pool gives the pages the
 * table is made of.  On success new_cr3 is the value to load into CR3: the
 * copy of the firmware's top level with the firmware's cache and PCID bits.
 * The call refuses five-level paging, a pool that runs out, and descriptors
 * outside the window.  A firmware that already maps the window's third-level
 * slot (EDK2's identity map of 48 physical address bits fills every
 * top-level slot) is not refused: the copy's slot is replaced by the
 * window, and the firmware's own tables are never written.
 */
enum zbl_uefi_runtime_pages_result
zbl_uefi_runtime_pages_build(
	uint64_t firmware_cr3,
	uint64_t cr4,
	const uint8_t *copies,
	UINTN copied_bytes,
	UINTN descriptor_size,
	struct zbl_page_pool *pool,
	uint64_t *new_cr3)
{
	const uint64_t *firmware_pml4;
	const uint64_t *firmware_pdpt;
	const EFI_MEMORY_DESCRIPTOR *descriptor;
	uint64_t *pml4;
	uint64_t *pdpt;
	uint64_t *page_directory;
	uint64_t window_entry;
	enum zbl_uefi_runtime_pages_result result;
	UINTN offset;
	unsigned index;

	/* Refuses a call with nowhere to put the table or nothing to build it from. */
	if (copies == 0 || pool == 0 || pool->base == 0 || new_cr3 == 0)
		return ZBL_UEFI_RUNTIME_PAGES_ARGUMENT;

	/* Refuses pool pages that are not aligned, descriptors too small or a ragged copy. */
	if (((uintptr_t)pool->base & (ZBL_PAGES_PAGE_SIZE - 1U)) != 0 ||
	    descriptor_size < ZBL6_UEFI_MEMORY_DESCRIPTOR_MIN_SIZE ||
	    (descriptor_size & 7U) != 0 ||
	    copied_bytes % descriptor_size != 0 ||
	    pool->used > pool->pages)
		return ZBL_UEFI_RUNTIME_PAGES_ARGUMENT;

	/* Refuses five-level paging, whose top level this table is not. */
	if ((cr4 & ZBL_PAGES_CR4_LA57) != 0)
		return ZBL_UEFI_RUNTIME_PAGES_LA57;

	/* Takes the page the copy of the firmware's top level goes in. */
	pml4 = take_page(pool);
	if (pml4 == 0)
		return ZBL_UEFI_RUNTIME_PAGES_POOL;

	/* Copies the firmware's top level, so every address it maps still reads. */
	firmware_pml4 = (const uint64_t *)(uintptr_t)(firmware_cr3 & ZBL_PAGES_ADDRESS_MASK);
	for (index = 0; index < ZBL_PAGES_ENTRIES; index++)
		pml4[index] = firmware_pml4[index];

	/* Takes the page the window's third level goes in. */
	pdpt = take_page(pool);
	if (pdpt == 0)
		return ZBL_UEFI_RUNTIME_PAGES_POOL;

	/* Starts the third level from the firmware's, when the firmware uses that top-level slot. */
	window_entry = pml4[ZBL_PAGES_WINDOW_PML4_INDEX];
	if ((window_entry & ZBL_PAGES_PRESENT) != 0) {
		firmware_pdpt = (const uint64_t *)(uintptr_t)(window_entry & ZBL_PAGES_ADDRESS_MASK);
		for (index = 0; index < ZBL_PAGES_ENTRIES; index++)
			pdpt[index] = firmware_pdpt[index];
	}

	/* Takes the page the window's second level goes in. */
	page_directory = take_page(pool);
	if (page_directory == 0)
		return ZBL_UEFI_RUNTIME_PAGES_POOL;

	/* Hooks the window into the copy of the top level through the new third level, over what the firmware mapped in that slot. */
	pdpt[ZBL_PAGES_WINDOW_PDPT_INDEX] = (uint64_t)(uintptr_t)page_directory | ZBL_PAGES_PRESENT | ZBL_PAGES_WRITE;
	pml4[ZBL_PAGES_WINDOW_PML4_INDEX] = (uint64_t)(uintptr_t)pdpt | ZBL_PAGES_PRESENT | ZBL_PAGES_WRITE;

	/* Maps the pages of every runtime descriptor at its place in the window. */
	for (offset = 0;
	     offset < copied_bytes;
	     offset += descriptor_size) {
		descriptor = (const EFI_MEMORY_DESCRIPTOR *)(const void *)(copies + offset);
		result = map_descriptor(pool, page_directory, descriptor);
		if (result != ZBL_UEFI_RUNTIME_PAGES_OK)
			return result;
	}

	/* Succeeded: the value for CR3 keeps the firmware's cache and PCID bits. */
	*new_cr3 = (uint64_t)(uintptr_t)pml4 | (firmware_cr3 & ZBL_PAGES_CR3_LOW_MASK);
	return ZBL_UEFI_RUNTIME_PAGES_OK;
}

/* Takes the next page of the pool, cleared, or null when none is left. */
static uint64_t *
take_page(
	struct zbl_page_pool *pool)
{
	uint64_t *page;
	unsigned index;

	/* Reports a pool that has given out all its pages. */
	if (pool->used >= pool->pages)
		return 0;

	/* Takes the page and clears it so no entry in it is present. */
	page = (uint64_t *)(void *)(pool->base + (uintptr_t)pool->used * ZBL_PAGES_PAGE_SIZE);
	pool->used++;
	for (index = 0; index < ZBL_PAGES_ENTRIES; index++)
		page[index] = 0;

	/* Succeeded: hands over the cleared page. */
	return page;
}

/* Maps each page of one runtime range at its virtual address, uncached when it is device memory. */
static enum zbl_uefi_runtime_pages_result
map_descriptor(
	struct zbl_page_pool *pool,
	uint64_t *page_directory,
	const EFI_MEMORY_DESCRIPTOR *descriptor)
{
	uint64_t *page_table;
	uint64_t flags;
	uint64_t bytes;
	uint64_t window_offset;
	uint64_t physical;
	uint64_t directory_entry;
	uint64_t page;
	unsigned directory_index;
	unsigned table_index;
	int uncached;

	/* Refuses a range whose addresses are not on a page or whose size is empty or beyond the window. */
	if ((descriptor->PhysicalStart & (ZBL_PAGES_PAGE_SIZE - 1U)) != 0 ||
	    (descriptor->VirtualStart & (ZBL_PAGES_PAGE_SIZE - 1U)) != 0 ||
	    descriptor->NumberOfPages == 0 ||
	    descriptor->NumberOfPages > ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE / ZBL_PAGES_PAGE_SIZE)
		return ZBL_UEFI_RUNTIME_PAGES_ARGUMENT;
	bytes = descriptor->NumberOfPages * ZBL_PAGES_PAGE_SIZE;

	/* Refuses a range that starts below the window or ends beyond it. */
	if (descriptor->VirtualStart < ZBL6_UEFI_RUNTIME_VIRTUAL_BASE)
		return ZBL_UEFI_RUNTIME_PAGES_ARGUMENT;
	window_offset = descriptor->VirtualStart - ZBL6_UEFI_RUNTIME_VIRTUAL_BASE;
	if (window_offset > ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE ||
	    bytes > ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE - window_offset)
		return ZBL_UEFI_RUNTIME_PAGES_ARGUMENT;

	/* Refuses a range whose physical addresses wrap or leave the 52 bits an entry holds. */
	if (descriptor->PhysicalStart > ZBL_PAGES_ADDRESS_MASK ||
	    bytes > ZBL_PAGES_ADDRESS_MASK - descriptor->PhysicalStart)
		return ZBL_UEFI_RUNTIME_PAGES_ARGUMENT;

	/*
	 * Device ranges, and ranges the firmware does not mark write-back,
	 * are mapped uncached: caching a register window reorders its
	 * accesses and a firmware flash writes through them.
	 */
	uncached = 0;
	if (descriptor->Type == EfiMemoryMappedIO) {
		uncached = 1;
	} else if (descriptor->Type == EfiMemoryMappedIOPortSpace) {
		uncached = 1;
	} else if ((descriptor->Attribute & ZBL_UEFI_MEMORY_WB) == 0) {
		uncached = 1;
	}

	/* Chooses the entry bits: present and writable, uncached for device memory, never NX or global. */
	flags = ZBL_PAGES_PRESENT | ZBL_PAGES_WRITE;
	if (uncached)
		flags |= ZBL_PAGES_WRITE_THROUGH | ZBL_PAGES_CACHE_DISABLE;

	/* Maps the range one page at a time, taking a page table for each 2 MiB it first touches. */
	for (page = 0;
	     page < descriptor->NumberOfPages;
	     page++) {
		directory_index = (unsigned)((window_offset + page * ZBL_PAGES_PAGE_SIZE) >> ZBL_PAGES_PD_SPAN_SHIFT);
		table_index = (unsigned)(((window_offset + page * ZBL_PAGES_PAGE_SIZE) >> 12) & 0x1ffU);

		/* Takes the page table for this 2 MiB, or follows the one an earlier page made. */
		directory_entry = page_directory[directory_index];
		if ((directory_entry & ZBL_PAGES_PRESENT) == 0) {
			page_table = take_page(pool);
			if (page_table == 0)
				return ZBL_UEFI_RUNTIME_PAGES_POOL;
			page_directory[directory_index] = (uint64_t)(uintptr_t)page_table | ZBL_PAGES_PRESENT | ZBL_PAGES_WRITE;
		} else {
			page_table = (uint64_t *)(uintptr_t)(directory_entry & ZBL_PAGES_ADDRESS_MASK);
		}

		/* Refuses two ranges that claim the same page of the window. */
		if ((page_table[table_index] & ZBL_PAGES_PRESENT) != 0)
			return ZBL_UEFI_RUNTIME_PAGES_ARGUMENT;

		/* Maps the page of the window to the page of the range. */
		physical = descriptor->PhysicalStart + page * ZBL_PAGES_PAGE_SIZE;
		page_table[table_index] = physical | flags;
	}

	/* Succeeded: every page of the range is mapped. */
	return ZBL_UEFI_RUNTIME_PAGES_OK;
}
