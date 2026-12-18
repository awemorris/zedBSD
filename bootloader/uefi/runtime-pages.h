/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The temporary page table the loader calls SetVirtualAddressMap on.
 */

#ifndef KERN_BOOTLOADER_UEFI_RUNTIME_PAGES_H
#define KERN_BOOTLOADER_UEFI_RUNTIME_PAGES_H

#include "include/uefi.h"
#include "bootloader/include/amd64-handoff.h"

/* The firmware's attribute for memory it accesses write-back cached. */
#define ZBL_UEFI_MEMORY_WB		0x0000000000000008ULL

/*
 * The most pages the table needs: the copy of the top level, the page
 * directory pointer table, the page directory and one page table for every
 * 2 MiB of the runtime window.
 */
#define ZBL_UEFI_RUNTIME_PAGES_MAX	(3U + (uint32_t)(ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE / 0x200000ULL))

/*
 * The outcome of building the table.
 *
 * Every value other than ZBL_UEFI_RUNTIME_PAGES_OK is a reason the table
 * could not be built, and is what the loader leaves as the detail of its
 * page table status.  The value 3 was a firmware that used the window's
 * slot; that is no longer a reason, and the number is not reused.
 */
enum zbl_uefi_runtime_pages_result {
	ZBL_UEFI_RUNTIME_PAGES_OK = 0,
	ZBL_UEFI_RUNTIME_PAGES_LA57 = 1,
	ZBL_UEFI_RUNTIME_PAGES_POOL = 2,
	ZBL_UEFI_RUNTIME_PAGES_ARGUMENT = 4,
};

/*
 * The 4 KiB pages the table is built from.
 *
 * base is the first page, aligned to 4 KiB, and is also its physical
 * address because the loader runs on an identity map; used pages have been
 * handed out from the front.
 */
struct zbl_page_pool {
	uint8_t *base;
	uint32_t pages;
	uint32_t used;
};

enum zbl_uefi_runtime_pages_result
zbl_uefi_runtime_pages_build(
	uint64_t firmware_cr3,
	uint64_t cr4,
	const uint8_t *copies,
	UINTN copied_bytes,
	UINTN descriptor_size,
	struct zbl_page_pool *pool,
	uint64_t *new_cr3);

#endif
