/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The range allocator of the nvrtx driver (the VRAM, the BAR1 window and the
 * work channel's addresses).
 *
 * The free runs are an array sorted by address.  A run is placed where it
 * leaves the fewest free pieces behind: a placement that fills a free run
 * exactly removes a hole, one at either end of a free run keeps the number
 * of holes, and only an aligned run in the middle of a free run adds one.
 * Among equal placements the smallest free run that holds it is used (so
 * large free runs stay whole), and then the highest, so the VRAM fills from
 * the top down, away from the firmware's picture at the bottom.  A freed
 * run is merged with the runs on either side.
 *
 * The array starts in the heap itself and grows when an allocation needs it,
 * never when a run is freed: the number of holes is at most the number of
 * taken runs plus one, and an allocation makes room for that bound first.
 * Nothing here touches the hardware or takes a lock: the caller serializes
 * the calls.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

#include "drivers/gpu/nvrtx/nvrtx-mem.h"

/* A place's pieces when no place was found yet: more than any real place leaves. */
#define HEAP_PIECES_NONE	3U

/*
 * Where a run would go in one free run, and what that leaves behind.
 *
 * pieces is how many free pieces stay of the free run (0, 1 or 2); spare is
 * how many bytes of it stay free.
 */
struct heap_place {
	uint32_t index;
	uint64_t address;
	uint32_t pieces;
	uint64_t spare;
};

static int heap_find(struct nvrtx_heap *heap, uint64_t size, uint64_t align, struct heap_place *place);
static void heap_weigh(const struct nvrtx_extent *extent, uint64_t address, uint64_t size, struct heap_place *candidate);
static int heap_better(const struct heap_place *candidate, const struct heap_place *best);
static int heap_room(struct nvrtx_heap *heap, uint32_t need);
static void heap_carve(struct nvrtx_heap *heap, uint32_t index, uint64_t address, uint64_t size);
static void heap_remove(struct nvrtx_heap *heap, uint32_t index);
static void heap_insert(struct nvrtx_heap *heap, uint32_t index, uint64_t base, uint64_t size);

/*
 * Starts a range whose every address from base up to top is free.
 *
 * A heap started before keeps the array it grew (nothing of it is handed out
 * any more); a zeroed heap starts with the records in place.  An empty or
 * reversed range has no free run at all.
 */
void
nvrtx_heap_init(
	struct nvrtx_heap *heap,
	uint64_t base,
	uint64_t top)
{
	/* A new heap records its runs in place. */
	if (heap->extents == NULL) {
		heap->extents = heap->first;
		heap->capacity = NVRTX_HEAP_EXTENTS_FIRST;
	}

	/* Records the range's bounds; no run is handed out. */
	heap->base = base;
	heap->top = top;
	heap->count = 0U;
	heap->taken = 0U;
	heap->free_bytes = 0U;
	heap->lost_bytes = 0U;

	/* An empty range keeps no run. */
	if (top <= base)
		return;

	/* The whole range is one free run. */
	heap->extents[0].base = base;
	heap->extents[0].size = top - base;
	heap->count = 1U;
	heap->free_bytes = top - base;
}

/*
 * Gives back the array a heap grew, leaving an empty heap.
 *
 * The heap may be started again afterwards.
 */
void
nvrtx_heap_fini(
	struct nvrtx_heap *heap)
{
	/* Frees an array of its own. */
	if (heap->extents != NULL && heap->extents != heap->first)
		kern_free(heap->extents);

	/* Nothing is free or taken any more. */
	heap->extents = heap->first;
	heap->capacity = NVRTX_HEAP_EXTENTS_FIRST;
	heap->count = 0U;
	heap->taken = 0U;
	heap->free_bytes = 0U;
	heap->lost_bytes = 0U;
	heap->base = 0U;
	heap->top = 0U;
}

/*
 * Takes a run of size bytes on an align boundary.
 *
 * align is a power of two (0 means 1).  Returns EINVAL for an empty size
 * or an align that is not a power of two, ENOSPC when no free run holds the
 * run or the heap already hands out the most runs it records, or ENOMEM when
 * the records could not grow.
 */
int
nvrtx_heap_alloc(
	struct nvrtx_heap *heap,
	uint64_t size,
	uint64_t align,
	uint64_t *address)
{
	struct heap_place place;
	uint32_t need;
	int error;

	/* A run has bytes, and its boundary is a power of two. */
	if (align == 0U)
		align = 1U;
	if (size == 0U)
		return EINVAL;
	if ((align & (align - 1U)) != 0U)
		return EINVAL;

	/* Finds the free run and the place in it that leave the fewest pieces. */
	error = heap_find(heap, size, align, &place);
	if (error != 0)
		return error;

	/*
	 * With one more run taken there may be one more hole: every hole gets
	 * a record before the run is handed out, so its free cannot run out
	 * of room.  The split below needs one record more than now as well.
	 */
	need = heap->taken + 2U;
	if (need < heap->count + 1U)
		need = heap->count + 1U;
	error = heap_room(heap, need);
	if (error != 0)
		return error;

	/* Takes the run out of the free run; one more run is the caller's. */
	heap_carve(heap, place.index, place.address, size);
	heap->taken++;

	/* Succeeded: the run is at the place found. */
	*address = place.address;
	return 0;
}

/*
 * Takes a run at a fixed address, which must be wholly free.
 *
 * Returns EINVAL for an empty or wrapping run, EBUSY when any of it is not
 * free, or ENOSPC or ENOMEM as nvrtx_heap_alloc() does.
 */
int
nvrtx_heap_reserve(
	struct nvrtx_heap *heap,
	uint64_t address,
	uint64_t size)
{
	struct nvrtx_extent *extent;
	uint32_t index;
	uint32_t need;
	int error;

	/* A run has bytes and does not wrap. */
	if (size == 0U || address + size < address)
		return EINVAL;

	/* Finds the free run that holds the whole of it. */
	for (index = 0U; index < heap->count; index++) {
		extent = &heap->extents[index];
		if (address < extent->base)
			continue;
		if (address + size > extent->base + extent->size)
			continue;

		/* Makes room for the hole its free may open, as an allocation does. */
		need = heap->taken + 2U;
		if (need < heap->count + 1U)
			need = heap->count + 1U;
		error = heap_room(heap, need);
		if (error != 0)
			return error;

		/* Takes the run out of that free run; one more run is the caller's. */
		heap_carve(heap, index, address, size);
		heap->taken++;

		/* Succeeded: the run is taken. */
		return 0;
	}

	/* Some of it is taken, or it lies outside the range. */
	return EBUSY;
}

/*
 * Gives a run back, merging it with the free runs it touches.
 *
 * Returns EINVAL for a run that is empty, outside the range or overlaps a
 * free run (a double free): the caller's error, and nothing changes.  A run
 * handed out whole always has room to be given back.  Only a part of a run
 * given back on its own can find the records full; they then grow, and if
 * they cannot, the part stays taken, is counted in lost_bytes, and ENOMEM
 * is returned.
 */
int
nvrtx_heap_free(
	struct nvrtx_heap *heap,
	uint64_t address,
	uint64_t size)
{
	struct nvrtx_extent *before;
	struct nvrtx_extent *after;
	uint32_t index;
	int joins_before;
	int joins_after;
	int error;

	/* The run lies inside the range. */
	if (size == 0U || address + size < address)
		return EINVAL;
	if (address < heap->base || address + size > heap->top)
		return EINVAL;

	/* Finds the first free run above the run. */
	for (index = 0U; index < heap->count; index++) {
		if (heap->extents[index].base > address)
			break;
	}

	/*
	 * The free runs on either side must not overlap it; when one ends
	 * where it starts, or starts where it ends, the run joins it.
	 */
	before = NULL;
	after = NULL;
	joins_before = 0;
	joins_after = 0;
	if (index > 0U) {
		before = &heap->extents[index - 1U];
		if (before->base + before->size > address)
			return EINVAL;
		if (before->base + before->size == address)
			joins_before = 1;
	}

	/* The same for the free run above. */
	if (index < heap->count) {
		after = &heap->extents[index];
		if (address + size > after->base)
			return EINVAL;
		if (address + size == after->base)
			joins_after = 1;
	}

	/* Merges the run into its neighbours, or adds it as a run of its own. */
	if (joins_before && joins_after) {
		before->size += size + after->size;
		heap_remove(heap, index);
	} else if (joins_before) {
		before->size += size;
	} else if (joins_after) {
		after->base = address;
		after->size += size;
	} else {
		/* A whole run always has a record here; only a part of one may need the records to grow. */
		error = heap_room(heap, heap->count + 1U);
		if (error != 0) {
			heap->lost_bytes += size;
			return ENOMEM;
		}

		heap_insert(heap, index, address, size);
	}

	/*
	 * The run is free again, and one fewer run is handed out (a part of a
	 * run given back on its own may have counted it already).
	 */
	heap->free_bytes += size;
	if (heap->taken > 0U)
		heap->taken--;

	/* Succeeded: the run is free. */
	return 0;
}

/*
 * Finds where a run of size bytes on an align boundary goes.
 *
 * Each free run that holds it offers its highest and its lowest aligned
 * place; the one that leaves the fewest pieces, then the fewest spare bytes,
 * then the highest address wins.  Returns ENOSPC when none holds it.
 */
static int
heap_find(
	struct nvrtx_heap *heap,
	uint64_t size,
	uint64_t align,
	struct heap_place *place)
{
	struct nvrtx_extent *extent;
	struct heap_place candidate;
	struct heap_place best;
	uint64_t mask;
	uint64_t end;
	uint64_t low;
	uint64_t high;
	uint32_t index;
	int better;

	/* No place is found yet. */
	mask = align - 1U;
	best.index = 0U;
	best.address = 0U;
	best.pieces = HEAP_PIECES_NONE;
	best.spare = 0U;

	/* Weighs the two places each free run offers. */
	for (index = 0U; index < heap->count; index++) {
		extent = &heap->extents[index];
		if (size > extent->size)
			continue;

		/* The highest place: the run ends at the free run's end, moved down to the boundary. */
		end = extent->base + extent->size;
		high = (end - size) & ~mask;
		if (high >= extent->base) {
			heap_weigh(extent, high, size, &candidate);
			candidate.index = index;
			better = heap_better(&candidate, &best);
			if (better)
				best = candidate;
		}

		/* The lowest place: the run starts at the free run's base, moved up to the boundary. */
		low = (extent->base + mask) & ~mask;
		if (low < extent->base)
			continue;
		if (low - extent->base > extent->size - size)
			continue;

		heap_weigh(extent, low, size, &candidate);
		candidate.index = index;
		better = heap_better(&candidate, &best);
		if (better)
			best = candidate;
	}

	/* No free run holds it. */
	if (best.pieces == HEAP_PIECES_NONE)
		return ENOSPC;

	/* Succeeded: the best place. */
	*place = best;
	return 0;
}

/* Says what placing a run at address in a free run that holds it leaves of the free run. */
static void
heap_weigh(
	const struct nvrtx_extent *extent,
	uint64_t address,
	uint64_t size,
	struct heap_place *candidate)
{
	/* A piece stays below the run, above it, or both. */
	candidate->address = address;
	candidate->pieces = 0U;
	if (address > extent->base)
		candidate->pieces++;
	if (address + size < extent->base + extent->size)
		candidate->pieces++;

	/* The bytes that stay free of the free run. */
	candidate->spare = extent->size - size;
}

/* Tells whether a place leaves fewer pieces, fewer spare bytes, or (all else equal) lies higher than the best so far. */
static int
heap_better(
	const struct heap_place *candidate,
	const struct heap_place *best)
{
	/* Fewer pieces keep the holes few. */
	if (candidate->pieces != best->pieces) {
		if (candidate->pieces < best->pieces)
			return 1;
		return 0;
	}

	/* A smaller free run used keeps the large ones whole. */
	if (candidate->spare != best->spare) {
		if (candidate->spare < best->spare)
			return 1;
		return 0;
	}

	/* The higher place keeps the low VRAM free longest. */
	if (candidate->address > best->address)
		return 1;

	return 0;
}

/*
 * Makes the records hold at least need free runs.
 *
 * The array grows to twice its size (or need, if more) up to
 * NVRTX_HEAP_EXTENTS_MAX.  Returns ENOSPC beyond that, or ENOMEM when the
 * larger array could not be had; the records are then as they were.
 */
static int
heap_room(
	struct nvrtx_heap *heap,
	uint32_t need)
{
	struct nvrtx_extent *grown;
	uint32_t capacity;
	uint32_t index;

	/* The records are already large enough, or cannot be. */
	if (need <= heap->capacity)
		return 0;
	if (need > NVRTX_HEAP_EXTENTS_MAX)
		return ENOSPC;

	/* Doubles the records, at least to need and at most to the bound. */
	capacity = heap->capacity * 2U;
	if (capacity < need)
		capacity = need;
	if (capacity > NVRTX_HEAP_EXTENTS_MAX)
		capacity = NVRTX_HEAP_EXTENTS_MAX;

	grown = kern_malloc((size_t)capacity * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	/* Moves the free runs over. */
	for (index = 0U; index < heap->count; index++)
		grown[index] = heap->extents[index];

	/* Gives back the old array unless it is the one in place. */
	if (heap->extents != heap->first)
		kern_free(heap->extents);

	heap->extents = grown;
	heap->capacity = capacity;

	/* Succeeded: the records hold need runs. */
	return 0;
}

/*
 * Takes a run out of the free run at index, which holds it, splitting the
 * free run when the run is in its middle.  The caller has made room for one
 * more record.
 */
static void
heap_carve(
	struct nvrtx_heap *heap,
	uint32_t index,
	uint64_t address,
	uint64_t size)
{
	struct nvrtx_extent *extent;
	uint64_t head;
	uint64_t tail;

	/* What stays free below and above the run. */
	extent = &heap->extents[index];
	head = address - extent->base;
	tail = extent->base + extent->size - (address + size);

	/* The free run goes, shrinks from one end, or splits in two. */
	if (head == 0U && tail == 0U) {
		heap_remove(heap, index);
	} else if (head == 0U) {
		extent->base += size;
		extent->size -= size;
	} else if (tail == 0U) {
		extent->size = head;
	} else {
		extent->size = head;
		heap_insert(heap, index + 1U, address + size, tail);
	}

	/* The run's bytes are no longer free. */
	heap->free_bytes -= size;
}

/* Removes the free run at index, moving the higher ones down. */
static void
heap_remove(
	struct nvrtx_heap *heap,
	uint32_t index)
{
	uint32_t at;

	/* Moves each higher run down one place. */
	for (at = index; at + 1U < heap->count; at++)
		heap->extents[at] = heap->extents[at + 1U];

	heap->count--;
}

/* Inserts a free run at index, moving the higher ones up; the caller has made room for it. */
static void
heap_insert(
	struct nvrtx_heap *heap,
	uint32_t index,
	uint64_t base,
	uint64_t size)
{
	uint32_t at;

	/* Moves each higher run up one place. */
	for (at = heap->count; at > index; at--)
		heap->extents[at] = heap->extents[at - 1U];

	/* Fills the opened place. */
	heap->extents[index].base = base;
	heap->extents[index].size = size;
	heap->count++;
}
