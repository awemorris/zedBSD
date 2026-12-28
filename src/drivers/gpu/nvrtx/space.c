/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The address spaces of the GPU (nvrtx-space.h): runs of VRAM and of
 * system-memory pages mapped at addresses a space hands out, taken out of it
 * again, and the regions of channels filled inside addresses taken first.
 *
 * Every write of page entries goes through space_entries_write(), which
 * drops the translations the GPU may have kept of the old ones before it
 * reports success.  So a run is reachable as written once a call returns 0,
 * and an unmap that returns 0 has left nothing of the run reachable.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <uapi/errno.h>

#include "drivers/gpu/nvrtx/nvrtx-gpu.h"
#include "drivers/gpu/nvrtx/nvrtx-space.h"

/* How many times a full space for the users' runs is told in the log. */
#define SPACE_VA_FULL_MARKS		8U

/* How many invalid entries an unmap writes at a time (a page of them). */
#define SPACE_INVALID_ENTRIES		512U

/* Invalid entries (all zero), so an unmap needs no memory of its own. */
static const uint8_t space_invalid_entries[SPACE_INVALID_ENTRIES * 8U];

static int space_entries_vram(uint8_t *entries, uint64_t physical, uint64_t pages, enum nvrtx_space_access access);
static int space_fill(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, const uint8_t *entries, uint64_t pages);
static int space_entries_write(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, const uint8_t *entries, uint64_t pages);

/*
 * Gives back the records the space's address heap grew.
 *
 * The tables and the resource manager's object are not touched: this is the
 * CPU's side alone, once the GPU is done with the space.
 */
void
nvrtx_space_fini(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space)
{
	UNUSED_PARAMETER(gpu);

	/* Gives back the array the heap grew. */
	nvrtx_heap_fini(&space->va);
}

/*
 * Maps a run of VRAM at the next free addresses of the space.
 *
 * The entries are of the access asked, and stale translations are dropped
 * before the call returns.  Returns the address in *va, ENOSPC when the
 * space is full, EINVAL for a run not on page boundaries, or ENODEV while
 * the space takes no mapping (nvrtx-space.h says what each return lets the
 * caller do with the memory).
 */
int
nvrtx_space_map_vram(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint64_t physical,
	uint64_t bytes,
	enum nvrtx_space_access access,
	uint64_t *va)
{
	uint8_t *entries;
	uint64_t pages;
	uint64_t address;
	uint64_t free_bytes;
	uint32_t runs;
	int full;
	int error;

	/* Whole pages only. */
	if (bytes == 0U || (bytes & 0xfffU) != 0U || (physical & 0xfffU) != 0U)
		return EINVAL;

	/* Takes the memory of the run's entries. */
	pages = bytes / NVRTX_GSP_PAGE_SIZE;
	entries = kern_malloc((size_t)pages * 8U);
	if (entries == NULL)
		return ENOMEM;

	/* Builds them with the access asked. */
	error = space_entries_vram(entries, physical, pages, access);
	if (error != 0) {
		kern_free(entries);
		return error;
	}

	/* Takes addresses and writes the entries there, while the space's invalidates end. */
	mutex_lock(&space->lock);

	error = ENODEV;
	if (space->ready != 0 && space->stuck == 0)
		error = nvrtx_heap_alloc(&space->va, bytes, NVRTX_GSP_PAGE_SIZE, &address);
	if (error == 0) {
		error = space_entries_write(gpu, space, address, entries, pages);
		if (error != 0)
			error = EBUSY;
	}

	/* A full space is told, the first few times, with what is left of it. */
	free_bytes = space->va.free_bytes;
	runs = space->va.count;
	full = 0;
	if (error == ENOSPC && space->va_full_marks < SPACE_VA_FULL_MARKS) {
		space->va_full_marks++;
		full = 1;
	}

	mutex_unlock(&space->lock);

	kern_free(entries);

	/* The mark is written outside the lock. */
	if (full != 0)
		nvrtx_stage_mark("work space full: %llu KiB asked, %llu KiB free in %u runs",
		    (unsigned long long)(bytes >> 10), (unsigned long long)(free_bytes >> 10), (unsigned)runs);

	/* Reports a full space or entries that could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the run is reachable at the address. */
	*va = address;
	return 0;
}

/*
 * Maps system-memory pages at the next free addresses of the space.
 *
 * The pages get consecutive addresses in order, with coherent, volatile
 * entries.  Only NVRTX_SPACE_WRITE is taken (EINVAL otherwise).  Returns as
 * nvrtx_space_map_vram() does.
 */
int
nvrtx_space_map_system(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	const uint64_t *pages,
	uint64_t count,
	enum nvrtx_space_access access,
	uint64_t *va)
{
	uint8_t *entries;
	uint64_t size;
	uint64_t address;
	int error;

	/* At least one page, neither privileged nor read-only. */
	if (count == 0U || access != NVRTX_SPACE_WRITE)
		return EINVAL;

	/* Builds the pages' entries. */
	size = count * NVRTX_GSP_PAGE_SIZE;
	entries = kern_malloc((size_t)count * 8U);
	if (entries == NULL)
		return ENOMEM;

	nvrtx_mmu_gr_entries_system(entries, pages, (size_t)count);

	/* Takes addresses and writes the entries there, while the space's invalidates end. */
	mutex_lock(&space->lock);

	error = ENODEV;
	if (space->ready != 0 && space->stuck == 0)
		error = nvrtx_heap_alloc(&space->va, size, NVRTX_GSP_PAGE_SIZE, &address);
	if (error == 0) {
		error = space_entries_write(gpu, space, address, entries, count);
		if (error != 0)
			error = EBUSY;
	}

	mutex_unlock(&space->lock);

	kern_free(entries);

	/* Reports a full space or entries that could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the pages are reachable at the address. */
	*va = address;
	return 0;
}

/*
 * Unmaps a run mapped by one of the map calls, or a region reserved, and
 * gives its addresses back.
 *
 * The caller has made sure no submitted work still reads the run (its fence
 * has passed).  The entries are cleared and stale translations dropped
 * before the addresses can be handed out again.  Returns EINVAL for a run
 * not on page boundaries, or EIO when the entries could not be cleared or
 * the drop did not end: the addresses then stay taken, and the run's memory
 * must stay taken too, until the GPU is started again.  Only a return of 0
 * lets the caller give it back.
 */
int
nvrtx_space_unmap(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint64_t va,
	uint64_t bytes)
{
	int error;

	/* Whole pages only. */
	if (bytes == 0U || (bytes & 0xfffU) != 0U || (va & 0xfffU) != 0U)
		return EINVAL;

	/* Clears the entries (no memory is needed for it), then gives the addresses back. */
	mutex_lock(&space->lock);

	error = space_entries_write(gpu, space, va, NULL, bytes / NVRTX_GSP_PAGE_SIZE);
	if (error == 0)
		(void)nvrtx_heap_free(&space->va, va, bytes);

	mutex_unlock(&space->lock);

	/* Reports entries that could not be cleared. */
	if (error != 0)
		return EIO;

	/* Succeeded: the addresses are free again. */
	return 0;
}

/*
 * Writes the entries of a run of VRAM already mapped again, of a memory
 * kind (NVRTX_MMU_KIND_*): the same pages at the same addresses, the kind in
 * each entry; stale translations are dropped before the call returns.
 *
 * The caller makes sure no work uses the run meanwhile.  Returns EINVAL for
 * a run not on page boundaries, ENOMEM, or the entries' write's error.
 */
int
nvrtx_space_remap_vram(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint64_t va,
	uint64_t physical,
	uint64_t bytes,
	uint32_t kind)
{
	uint8_t *entries;
	uint64_t pages;
	int error;

	/* Whole pages only. */
	if (bytes == 0U || (bytes & 0xfffU) != 0U || (physical & 0xfffU) != 0U || (va & 0xfffU) != 0U)
		return EINVAL;

	/* The run's entries of the kind. */
	pages = bytes / NVRTX_GSP_PAGE_SIZE;
	entries = kern_malloc((size_t)pages * 8U);
	if (entries == NULL)
		return ENOMEM;
	nvrtx_mmu_gr_entries_vram_kind(entries, physical, pages, kind);

	/* Written over the old ones under the space's lock. */
	mutex_lock(&space->lock);

	error = space_entries_write(gpu, space, va, entries, pages);

	mutex_unlock(&space->lock);

	kern_free(entries);

	/* Reports entries that could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the run is of the kind. */
	return 0;
}

/*
 * Takes bytes of the space's addresses on their own boundary, with nothing
 * mapped there; the fill calls put entries inside them, and
 * nvrtx_space_unmap() gives all of them back.
 *
 * Returns the address in *va, ENODEV while the space takes no mapping,
 * EINVAL for bytes not on page boundaries, or the heap's error.
 */
int
nvrtx_space_reserve(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint64_t bytes,
	uint64_t align,
	uint64_t *va)
{
	int error;

	UNUSED_PARAMETER(gpu);

	/* Whole pages only. */
	if ((bytes & 0xfffU) != 0U)
		return EINVAL;

	/* Takes the addresses, while the space's invalidates end. */
	mutex_lock(&space->lock);

	error = ENODEV;
	if (space->ready != 0 && space->stuck == 0)
		error = nvrtx_heap_alloc(&space->va, bytes, align, va);

	mutex_unlock(&space->lock);

	/* Reports a full space, or one that takes no new mapping. */
	if (error != 0)
		return error;

	/* Succeeded: the addresses are the caller's. */
	return 0;
}

/*
 * Puts the entries of a run of VRAM inside addresses nvrtx_space_reserve()
 * took, with the access asked; stale translations are dropped before the
 * call returns.  Returns EINVAL, ENOMEM, ENODEV once the space takes no new
 * mapping (nothing is written then), or EBUSY (nvrtx-space.h).
 */
int
nvrtx_space_fill_vram(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint64_t va,
	uint64_t physical,
	uint64_t bytes,
	enum nvrtx_space_access access)
{
	uint8_t *entries;
	uint64_t pages;
	int error;

	/* Whole pages only. */
	if (bytes == 0U || (bytes & 0xfffU) != 0U || (physical & 0xfffU) != 0U || (va & 0xfffU) != 0U)
		return EINVAL;

	/* Takes the memory of the run's entries. */
	pages = bytes / NVRTX_GSP_PAGE_SIZE;
	entries = kern_malloc((size_t)pages * 8U);
	if (entries == NULL)
		return ENOMEM;

	/* Builds them with the access asked. */
	error = space_entries_vram(entries, physical, pages, access);
	if (error != 0) {
		kern_free(entries);
		return error;
	}

	/* Writes them into the space's tables. */
	error = space_fill(gpu, space, va, entries, pages);
	kern_free(entries);
	if (error != 0)
		return error;

	/* Succeeded: the run is reachable at va. */
	return 0;
}

/*
 * Puts coherent, volatile entries of system-memory pages inside addresses
 * nvrtx_space_reserve() took.  Only NVRTX_SPACE_WRITE is taken (EINVAL
 * otherwise).  Returns as nvrtx_space_fill_vram() does.
 */
int
nvrtx_space_fill_system(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint64_t va,
	const uint64_t *pages,
	uint64_t count,
	enum nvrtx_space_access access)
{
	uint8_t *entries;
	int error;

	/* At least one page, on a page boundary, neither privileged nor read-only. */
	if (count == 0U || (va & 0xfffU) != 0U || access != NVRTX_SPACE_WRITE)
		return EINVAL;

	/* Builds the pages' entries. */
	entries = kern_malloc((size_t)count * 8U);
	if (entries == NULL)
		return ENOMEM;
	nvrtx_mmu_gr_entries_system(entries, pages, (size_t)count);

	/* Writes them into the space's tables. */
	error = space_fill(gpu, space, va, entries, count);
	kern_free(entries);
	if (error != 0)
		return error;

	/* Succeeded: the pages are reachable at va. */
	return 0;
}

/* Builds the VRAM entries of a run with an access, or refuses (EINVAL) an access there are no entries for. */
static int
space_entries_vram(
	uint8_t *entries,
	uint64_t physical,
	uint64_t pages,
	enum nvrtx_space_access access)
{
	/* One builder for each access. */
	switch (access) {
	case NVRTX_SPACE_WRITE:
		nvrtx_mmu_gr_entries_vram(entries, physical, pages);
		return 0;
	case NVRTX_SPACE_PRIVILEGED:
		nvrtx_mmu_gr_entries_privileged(entries, physical, pages, 0);
		return 0;
	case NVRTX_SPACE_PRIVILEGED_READ_ONLY:
		nvrtx_mmu_gr_entries_privileged(entries, physical, pages, 1);
		return 0;
	}

	/* No entries are built for another value. */
	return EINVAL;
}

/* Writes entries at addresses already taken, under the space's lock, unless the space takes no new mapping. */
static int
space_fill(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint64_t va,
	const uint8_t *entries,
	uint64_t pages)
{
	int error;

	/* The entries, while the space's invalidates end; entries that did not all take keep the run. */
	mutex_lock(&space->lock);

	error = ENODEV;
	if (space->stuck == 0) {
		error = space_entries_write(gpu, space, va, entries, pages);
		if (error != 0)
			error = EBUSY;
	}

	mutex_unlock(&space->lock);

	/* Reports a refused write, or entries that did not all take. */
	if (error != 0)
		return error;

	/* Succeeded: the run maps as written. */
	return 0;
}

/*
 * Writes a run of page entries into the space's tables, or invalid ones
 * without entries (NULL), and drops the stale translations.  Only a return
 * of 0 says that the GPU reaches the run as written and no longer as before.
 * The caller holds the space's lock.
 */
static int
space_entries_write(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint64_t va,
	const uint8_t *entries,
	uint64_t pages)
{
	uint64_t done;
	uint64_t piece;
	size_t offset;
	int error;

	/* The run's first entry; the rest follow it (the tables lie in page order). */
	offset = nvrtx_mmu_gr_pte_offset(NVRTX_WORK_VA_BASE, NVRTX_WORK_VA_BYTES, va);
	if (offset == 0U)
		return EINVAL;

	/* Writes the entries, or the invalid ones in pieces. */
	error = 0;
	if (entries != NULL)
		error = nvrtx_vram_write(gpu, space->root + offset, entries, (size_t)pages * 8U);
	for (done = 0U; error == 0 && entries == NULL && done < pages; done += piece) {
		piece = pages - done;
		if (piece > SPACE_INVALID_ENTRIES)
			piece = SPACE_INVALID_ENTRIES;
		error = nvrtx_vram_write(gpu, space->root + offset + done * 8U, space_invalid_entries, (size_t)piece * 8U);
	}

	/* Reports entries that were not wholly written. */
	if (error != 0)
		return error;

	/* Drops what the GPU may have kept of the old entries; an invalidate that does not end stops new mappings. */
	error = nvrtx_flush_tlb(gpu, space->root);
	if (error == ETIMEDOUT)
		space->stuck = 1;

	/* Reports a drop that did not end. */
	if (error != 0)
		return error;

	/* Succeeded: the run maps as written. */
	return 0;
}
