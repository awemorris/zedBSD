/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The range allocator of the nvrtx driver, which touches no hardware.
 *
 * One allocator hands out runs of the VRAM the driver may use (the buffer
 * objects, page tables and surfaces, from vram-window on); a second one
 * hands out runs of the CPU's window onto the VRAM (BAR1); a third one the
 * addresses of the work channel's space.  Each keeps its free runs in order,
 * places a new run where it leaves the fewest pieces behind (high in the
 * range on a tie, away from the low VRAM the firmware's picture lies in),
 * and merges a freed run with its neighbours.  The caller serializes the
 * calls.
 */

#ifndef DRIVERS_GPU_NVRTX_MEM_H
#define DRIVERS_GPU_NVRTX_MEM_H

#include <stdint.h>

/* How many free runs an allocator records in place, before it needs an array of its own. */
#define NVRTX_HEAP_EXTENTS_FIRST	64U

/* The most free runs an allocator records (16 MiB of records), which bounds how many runs it hands out. */
#define NVRTX_HEAP_EXTENTS_MAX		(1U << 20)

/*
 * One run of the VRAM the driver handed out (a buffer object).
 *
 * The VRAM run is whole 4 KiB pages; while bar1_mapped is set the run is
 * also mapped at bar1 in the CPU's window, so the CPU reads and writes it
 * there.  The owner frees it with nvrtx_bo_free(), which unmaps it first.
 */
struct nvrtx_bo {
	uint64_t vram;
	uint64_t size;
	uint64_t bar1;
	int bar1_mapped;
};

/*
 * One free run of a range: its first address and its length.
 */
struct nvrtx_extent {
	uint64_t base;
	uint64_t size;
};

/*
 * One range the driver hands runs of out.
 *
 * The free runs are sorted by address and never touch one another (a freed
 * run is merged into its neighbours), so count is the number of holes.  Two
 * holes always have a taken run between them, so count never exceeds
 * taken + 1; an allocation makes room for that bound before it hands a run
 * out, so a free of a whole run always has a record for the hole it may
 * open and never fails for lack of room.  The range itself is [base, top).
 * free_bytes is the sum of the free runs.
 *
 * extents points at first until more holes are needed, then at an array
 * from kern_malloc() that nvrtx_heap_fini() gives back.  A zeroed heap is
 * a valid empty one.
 */
struct nvrtx_heap {
	uint64_t base;
	uint64_t top;
	struct nvrtx_extent *extents;
	uint32_t count;
	uint32_t capacity;
	/* How many runs are handed out and not given back. */
	uint32_t taken;
	uint64_t free_bytes;
	/* Bytes given back as part of a run that was not handed out whole and had no record left; they stay taken. */
	uint64_t lost_bytes;
	struct nvrtx_extent first[NVRTX_HEAP_EXTENTS_FIRST];
};

void nvrtx_heap_init(struct nvrtx_heap *heap, uint64_t base, uint64_t top);
void nvrtx_heap_fini(struct nvrtx_heap *heap);
int nvrtx_heap_alloc(struct nvrtx_heap *heap, uint64_t size, uint64_t align, uint64_t *address);
int nvrtx_heap_reserve(struct nvrtx_heap *heap, uint64_t address, uint64_t size);
int nvrtx_heap_free(struct nvrtx_heap *heap, uint64_t address, uint64_t size);

#endif
