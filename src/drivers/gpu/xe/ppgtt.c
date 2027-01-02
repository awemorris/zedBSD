/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The per-process GPU address spaces of an xe device (see xe.h, struct
 * xe_ppgtt).
 *
 * A space is a tree of 4 KiB tables, 512 entries each; the graphics IP
 * says how many levels (five on Xe2: 48 address bits, of which the root
 * resolves the top nine but uses only its first entry).  The tables are
 * kernel objects the GPU reads by their bus addresses; a new table starts
 * with every entry empty.  The levels that may map pages (4 KiB, 2 MiB,
 * 1 GiB) take a null page as their empty entry; each level above takes a
 * pointer to a scratch table of the level below, whose entries are all
 * empty in turn, so the GPU's prefetch of an unused address reads zeros
 * instead of faulting.
 *
 * Mappings are made page by page at level 0.  An unmap returns the entries
 * to the empty one and leaves the tables, which go with the space.  The
 * GPU learns of a changed entry by a TLB invalidation through the GuC,
 * which the submission asks for.
 *
 * The GPU's walk of the tables does not snoop the CPU's caches (graphics
 * 12.70 and later), so every entry written is flushed to memory at once.
 *
 * Fact referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_bo.c (PPGTT PTE
 * lookups are non-coherent from Xe_LPG on; page tables are mapped
 * write-combining there).
 */

#include "xe.h"
#include "session.h"
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>

static int xe_ppgtt_table_create(struct xe_ppgtt *ppgtt, unsigned level, struct xe_page_table **table);
static void xe_ppgtt_table_destroy(struct xe_ppgtt *ppgtt, struct xe_page_table *table);
static int xe_ppgtt_walk(struct xe_ppgtt *ppgtt, uint64_t gpu_address, unsigned create, uint64_t **entry);
static void xe_ppgtt_fill(struct xe_object *page, uint64_t entry);

/*
 * Creates an empty per-process address space.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pt.c
 * (__xe_pt_empty_pte(), xe_pt_create_scratch(), xe_pt_populate_empty()).
 */
int
drv_xe_ppgtt_create(
	struct xe_device *device,
	struct xe_ppgtt *ppgtt)
{
	const struct xe_graphics_ip *ip;
	unsigned level;
	unsigned cached;
	int error;

	/* Starts from a space without tables. */
	kern_memset(ppgtt, 0, sizeof(*ppgtt));
	ppgtt->device = device;
	ip = device->gts[XE_GT_PRIMARY].graphics;

	/* The tree has the levels the graphics IP walks, at least one above the page levels. */
	ppgtt->levels = ip->page_table_levels;
	if (ppgtt->levels > XE_PT_LEVELS_MAX || ppgtt->levels <= XE_PT_LARGE_LEVEL_MAX + 1U)
		return ENOTSUP;

	/* The page levels' empty entry is a null page of the level. */
	cached = ip->pat_kernel_cached;
	for (level = 0U; level <= XE_PT_LARGE_LEVEL_MAX; level++)
		ppgtt->empty_entry[level] = drv_xe_pt_null_entry(level, cached);

	/*
	 * Each level from the top page level up to below the root gets a
	 * scratch table of its empty entries, and the level above takes a
	 * pointer to it as its own empty entry.
	 */
	for (level = XE_PT_LARGE_LEVEL_MAX; level + 1U < ppgtt->levels; level++) {
		/* Makes the level's scratch table. */
		error = drv_xe_object_create(device, XE_PAGE_BYTES, &ppgtt->scratch[level]);
		if (error != 0) {
			drv_xe_ppgtt_destroy(ppgtt);
			return error;
		}

		xe_ppgtt_fill(&ppgtt->scratch[level], ppgtt->empty_entry[level]);

		/* The level above points at it. */
		error = drv_xe_pt_table_entry(ppgtt->scratch[level].buffer.device_address,
					      cached,
					      &ppgtt->empty_entry[level + 1U]);
		if (error != 0) {
			drv_xe_ppgtt_destroy(ppgtt);
			return error;
		}
	}

	/* Makes the root, all of whose entries are empty. */
	error = xe_ppgtt_table_create(ppgtt, ppgtt->levels - 1U, &ppgtt->root);
	if (error != 0) {
		drv_xe_ppgtt_destroy(ppgtt);
		return error;
	}

	/* Succeeded: the space maps nothing and every address reads zeros. */
	return 0;
}

/*
 * Maps a contiguous run of bus addresses at a GPU address, page by page.
 *
 * Every table the run needs is made before the run's first entry is
 * written, so a failure maps nothing and the caller keeps no page for it.
 */
int
drv_xe_ppgtt_map(
	struct xe_ppgtt *ppgtt,
	uint64_t gpu_address,
	uint64_t bus_address,
	uint64_t bytes,
	unsigned pat_index,
	unsigned writable)
{
	uint64_t offset;
	uint64_t address;
	uint64_t end;
	uint64_t span;
	uint64_t entry_value;
	uint64_t *entry;
	int error;

	/* A run must be whole pages at page-aligned addresses. */
	if (bytes == 0U || (bytes % XE_PAGE_BYTES) != 0U)
		return EINVAL;
	if ((gpu_address % XE_PAGE_BYTES) != 0U)
		return EINVAL;

	/* A first and a last page whose entries encode have only encodable pages between them. */
	error = drv_xe_pt_page_entry(bus_address, 0U, pat_index, writable, &entry_value);
	if (error != 0)
		return error;

	error = drv_xe_pt_page_entry(bus_address + bytes - XE_PAGE_BYTES, 0U, pat_index, writable, &entry_value);
	if (error != 0)
		return error;

	/*
	 * Makes the missing tables, one walk for each level-0 table the run
	 * reaches.  A table a failed run made stays empty, for a later run or
	 * the space's end.
	 */
	span = (uint64_t)XE_TABLE_ENTRIES * XE_PAGE_BYTES;
	end = gpu_address + bytes;
	for (address = gpu_address; address < end; address = (address & ~(span - 1U)) + span) {
		error = xe_ppgtt_walk(ppgtt, address, 1U, &entry);
		if (error != 0)
			return error;
	}

	/* Writes each page's entry; the encodings and the tables are there, so neither step fails. */
	for (offset = 0U; offset < bytes; offset += XE_PAGE_BYTES) {
		error = drv_xe_pt_page_entry(bus_address + offset, 0U, pat_index, writable, &entry_value);
		if (error != 0)
			return error;

		error = xe_ppgtt_walk(ppgtt, gpu_address + offset, 0U, &entry);
		if (error != 0)
			return error;

		*entry = entry_value;
		drv_xe_cpu_flush(entry, sizeof(*entry));
	}

	/* Succeeded: the run is mapped. */
	return 0;
}

/*
 * Returns a range of GPU addresses to the empty entry.
 */
void
drv_xe_ppgtt_unmap(
	struct xe_ppgtt *ppgtt,
	uint64_t gpu_address,
	uint64_t bytes)
{
	uint64_t offset;
	uint64_t *entry;
	int error;

	/* Empties each page's entry that has a table. */
	for (offset = 0U; offset < bytes; offset += XE_PAGE_BYTES) {
		/* A page without a table was never mapped. */
		error = xe_ppgtt_walk(ppgtt, gpu_address + offset, 0U, &entry);
		if (error != 0)
			continue;

		*entry = ppgtt->empty_entry[0];
		drv_xe_cpu_flush(entry, sizeof(*entry));
	}
}

/*
 * Frees every table of an address space.
 */
void
drv_xe_ppgtt_destroy(
	struct xe_ppgtt *ppgtt)
{
	unsigned level;

	/* Frees the tree from the root down. */
	if (ppgtt->root != NULL) {
		xe_ppgtt_table_destroy(ppgtt, ppgtt->root);
		ppgtt->root = NULL;
	}

	/* Frees the scratch tables. */
	for (level = 0U; level < XE_PT_LEVELS_MAX; level++)
		drv_xe_object_destroy(ppgtt->device, &ppgtt->scratch[level]);
}

/* Makes a table of a level whose entries are all the level's empty entry. */
static int
xe_ppgtt_table_create(
	struct xe_ppgtt *ppgtt,
	unsigned level,
	struct xe_page_table **table)
{
	struct xe_page_table *created;
	int error;

	/* Allocates the table's record. */
	created = kern_calloc(1U, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	created->level = level;

	/* A table above level 0 keeps the tables its entries point at. */
	if (level != 0U) {
		created->children = kern_calloc(XE_TABLE_ENTRIES, sizeof(*created->children));
		if (created->children == NULL) {
			kern_free(created);
			return ENOMEM;
		}
	}

	/* Allocates the table's page and fills it with empty entries. */
	error = drv_xe_object_create(ppgtt->device, XE_PAGE_BYTES, &created->page);
	if (error != 0) {
		if (created->children != NULL)
			kern_free(created->children);
		kern_free(created);
		return error;
	}

	xe_ppgtt_fill(&created->page, ppgtt->empty_entry[level]);
	drv_gpu_account_system(ppgtt->account, XE_PAGE_BYTES, 1);

	/* Succeeded: the caller links the table into the tree. */
	*table = created;
	return 0;
}

/* Frees a table and every table below it. */
static void
xe_ppgtt_table_destroy(
	struct xe_ppgtt *ppgtt,
	struct xe_page_table *table)
{
	unsigned index;

	/* Frees the tables below first. */
	if (table->children != NULL) {
		for (index = 0U; index < XE_TABLE_ENTRIES; index++) {
			if (table->children[index] != NULL)
				xe_ppgtt_table_destroy(ppgtt, table->children[index]);
		}

		kern_free(table->children);
	}

	/* Then the table itself. */
	drv_xe_object_destroy(ppgtt->device, &table->page);
	drv_gpu_account_system(ppgtt->account, XE_PAGE_BYTES, 0);
	kern_free(table);
}

/*
 * Finds the level-0 entry of a GPU address, making the missing tables on
 * the way when asked.  Returns 0, ENOENT when a table is missing and none
 * is made, or the failure of making one.
 */
static int
xe_ppgtt_walk(
	struct xe_ppgtt *ppgtt,
	uint64_t gpu_address,
	unsigned create,
	uint64_t **entry)
{
	struct xe_page_table *table;
	struct xe_page_table *child;
	uint64_t *entries;
	uint64_t pointer;
	unsigned index;
	int error;

	/* Descends from the root to the level-0 table. */
	table = ppgtt->root;
	while (table->level != 0U) {
		index = drv_xe_pt_index(gpu_address, table->level);
		child = table->children[index];

		/* A missing table is made, or the walk ends here. */
		if (child == NULL) {
			/* Only a mapping makes tables. */
			if (create == 0U)
				return ENOENT;

			error = xe_ppgtt_table_create(ppgtt, table->level - 1U, &child);
			if (error != 0)
				return error;

			/* Points the entry at the new table. */
			(void)drv_xe_pt_table_entry(child->page.buffer.device_address,
						    ppgtt->device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached,
						    &pointer);
			entries = table->page.buffer.address;
			entries[index] = pointer;
			drv_xe_cpu_flush(&entries[index], sizeof(entries[index]));
			table->children[index] = child;
		}

		table = child;
	}

	/* Succeeded: the address's entry in its level-0 table. */
	entries = table->page.buffer.address;
	*entry = &entries[drv_xe_pt_index(gpu_address, 0U)];
	return 0;
}

/* Writes one entry over every slot of a table page. */
static void
xe_ppgtt_fill(
	struct xe_object *page,
	uint64_t entry)
{
	uint64_t *entries;
	unsigned index;

	/* Every slot takes the entry. */
	entries = page->buffer.address;
	for (index = 0U; index < XE_TABLE_ENTRIES; index++)
		entries[index] = entry;

	/* The GPU reads the table from memory, not the CPU's caches. */
	drv_xe_cpu_flush(entries, XE_TABLE_ENTRIES * sizeof(*entries));
}
