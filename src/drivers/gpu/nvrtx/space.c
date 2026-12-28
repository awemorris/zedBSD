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
 *
 * The driver's space has its tables in one block, made before any mapping.
 * A space with a table of its own for each 2 MiB makes the tables a run
 * needs before the run's first entry is written: all the VRAM first, each
 * table cleared, then named in the directory above, and the one drop of the
 * translations after the run's entries covers those names too.  A table
 * stays with its space, so an unmap needs no memory.
 *
 * A space with tables of its own is made (nvrtx_space_open()) with its upper
 * levels, whose first tables are the driver's shared ones, and the resource
 * manager's object that takes the root; closing takes the root back, frees
 * the object and drops the translations under the root before any of its
 * VRAM is given back.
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

/* The VRAM a space takes for its tables at a time, and the tables of one page each it holds. */
#define SPACE_CHUNK_BYTES		0x10000U
#define SPACE_CHUNK_TABLES		(SPACE_CHUNK_BYTES / NVRTX_GSP_PAGE_SIZE)

/*
 * A run of VRAM a space cuts its last level tables from.  Its tables are
 * given out from the front and never come back one by one; the chunk goes
 * with the space, which holds it in its list.
 */
struct nvrtx_space_chunk {
	struct nvrtx_space_chunk *next;
	struct nvrtx_bo bo;
	uint32_t used;
};

/* Invalid entries (all zero), so an unmap needs no memory of its own. */
static const uint8_t space_invalid_entries[SPACE_INVALID_ENTRIES * 8U];

static int space_entries_vram(uint8_t *entries, uint64_t physical, uint64_t pages, enum nvrtx_space_access access);
static int space_entries_system(uint8_t *entries, const uint64_t *pages, size_t count, enum nvrtx_space_access access);
static int space_fill(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, const uint8_t *entries, uint64_t pages);
static int space_entries_write(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, const uint8_t *entries, uint64_t pages);
static int space_entries_put_block(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, const uint8_t *entries, uint64_t pages);
static int space_entries_put_tables(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, const uint8_t *entries, uint64_t pages);
static int space_range_inside(uint64_t va, uint64_t pages);
static int space_tables_make(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, uint64_t pages);
static int space_chunk_add(struct nvrtx_gpu *gpu, struct nvrtx_space *space);
static uint64_t space_table_spare(const struct nvrtx_space *space, uint64_t index);
static uint64_t space_table_take(struct nvrtx_space *space);
static int space_directories_make(struct nvrtx_gpu *gpu, struct nvrtx_space *space);
static int space_register(struct nvrtx_gpu *gpu, struct nvrtx_space *space);
static int space_unregister(struct nvrtx_gpu *gpu, struct nvrtx_space *space);
static void space_release(struct nvrtx_gpu *gpu, struct nvrtx_space *space);

/*
 * Makes a space with tables of its own (nvrtx-space.h says what a failure
 * leaves): the upper levels in the VRAM, the resource manager's object and
 * its root, and the first drop of the translations under it.  Mappings are
 * taken once it returns 0.  Returns ENODEV once the resource manager stopped
 * answering or before the shared tables are made, ENOMEM, ENOSPC, or the
 * error of the step that failed.
 */
int
nvrtx_space_open(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint32_t handle)
{
	int error;

	/* Nothing is taken for a resource manager that no longer answers, or without the shared tables. */
	if (gpu->rpc_unanswered != 0 || gpu->work.shared_made == 0)
		return ENODEV;

	/* The record: its lock, its handle, its tables' places and the addresses for runs and regions. */
	(void)mutex_init(&space->lock, LOCK_RANK_DEVICE, "nvrtx space");
	space->handle = handle;
	space->table = kern_calloc(NVRTX_SPACE_TABLES, sizeof(*space->table));
	if (space->table == NULL)
		return ENOMEM;
	nvrtx_heap_init(&space->va, NVRTX_WORK_VA_USER, NVRTX_WORK_VA_TOP);

	/* The upper levels, then the object that takes their root. */
	error = space_directories_make(gpu, space);
	if (error == 0)
		error = space_register(gpu, space);
	if (error != 0) {
		/* What a call may still hold stays with the record. */
		if (space->stuck == 0)
			space_release(gpu, space);
		return error;
	}

	/* The space takes mappings from now on. */
	mutex_lock(&space->lock);
	space->ready = 1;
	mutex_unlock(&space->lock);

	/* Succeeded: the space is the caller's. */
	return 0;
}

/*
 * Closes a space nothing uses any more: its root back from the resource
 * manager, the object freed, the translations under the root dropped, then
 * its chunks, upper levels, record of tables and address records given back.
 * The shared tables stay.
 *
 * Returns 0, or EBUSY when the space still holds a mapping, its invalidates
 * end no more or one of those calls failed: nothing is given back then, and
 * the space stays as it is until the GPU is started again.
 */
int
nvrtx_space_close(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space)
{
	int held;
	int error;

	/* No new mapping from now on; one that is still held keeps the space. */
	mutex_lock(&space->lock);

	space->ready = 0;
	held = 0;
	if (space->mapped_pages != 0U || space->stuck != 0)
		held = 1;

	mutex_unlock(&space->lock);

	if (held != 0)
		return EBUSY;

	/* The resource manager lets go of the space, and the GPU of the old translations. */
	error = space_unregister(gpu, space);
	if (error != 0) {
		mutex_lock(&space->lock);
		space->stuck = 1;
		mutex_unlock(&space->lock);
		return EBUSY;
	}

	/* Nothing reads the space's memory: it goes back. */
	space_release(gpu, space);

	/* Succeeded: the record may be freed. */
	return 0;
}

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
		error = space_tables_make(gpu, space, address, pages);
		if (error != 0)
			(void)nvrtx_heap_free(&space->va, address, bytes);
	}
	if (error == 0) {
		/* Counted before the entries go in: a run that may be reachable is held. */
		space->mapped_pages += pages;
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
 * entries of the access asked.  Returns as nvrtx_space_map_vram() does.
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

	/* At least one page. */
	if (count == 0U)
		return EINVAL;

	/* Takes the memory of the pages' entries. */
	size = count * NVRTX_GSP_PAGE_SIZE;
	entries = kern_malloc((size_t)count * 8U);
	if (entries == NULL)
		return ENOMEM;

	/* Builds them with the access asked. */
	error = space_entries_system(entries, pages, (size_t)count, access);
	if (error != 0) {
		kern_free(entries);
		return error;
	}

	/* Takes addresses and writes the entries there, while the space's invalidates end. */
	mutex_lock(&space->lock);

	error = ENODEV;
	if (space->ready != 0 && space->stuck == 0)
		error = nvrtx_heap_alloc(&space->va, size, NVRTX_GSP_PAGE_SIZE, &address);
	if (error == 0) {
		error = space_tables_make(gpu, space, address, count);
		if (error != 0)
			(void)nvrtx_heap_free(&space->va, address, size);
	}
	if (error == 0) {
		/* Counted before the entries go in: a run that may be reachable is held. */
		space->mapped_pages += count;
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
	int freed;
	int error;

	/* Whole pages only. */
	if (bytes == 0U || (bytes & 0xfffU) != 0U || (va & 0xfffU) != 0U)
		return EINVAL;

	/* Clears the entries (no memory is needed for it), then gives the addresses back. */
	mutex_lock(&space->lock);

	error = space_entries_write(gpu, space, va, NULL, bytes / NVRTX_GSP_PAGE_SIZE);
	freed = EINVAL;
	if (error == 0)
		freed = nvrtx_heap_free(&space->va, va, bytes);
	if (freed == 0)
		space->mapped_pages -= bytes / NVRTX_GSP_PAGE_SIZE;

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
	if (error == 0)
		space->mapped_pages += bytes / NVRTX_GSP_PAGE_SIZE;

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
 * nvrtx_space_reserve() took, with the access asked.  Returns as
 * nvrtx_space_fill_vram() does.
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

	/* At least one page, on a page boundary. */
	if (count == 0U || (va & 0xfffU) != 0U)
		return EINVAL;

	/* Takes the memory of the pages' entries. */
	entries = kern_malloc((size_t)count * 8U);
	if (entries == NULL)
		return ENOMEM;

	/* Builds them with the access asked. */
	error = space_entries_system(entries, pages, (size_t)count, access);
	if (error != 0) {
		kern_free(entries);
		return error;
	}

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
	case NVRTX_SPACE_READ_ONLY:
		nvrtx_mmu_gr_entries_vram_read_only(entries, physical, pages);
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

/* Builds the system-memory entries of pages with an access, or refuses (EINVAL) an access there are no entries for. */
static int
space_entries_system(
	uint8_t *entries,
	const uint64_t *pages,
	size_t count,
	enum nvrtx_space_access access)
{
	/* The privilege and the read-only bit of each access. */
	switch (access) {
	case NVRTX_SPACE_WRITE:
		nvrtx_mmu_gr_entries_system(entries, pages, count);
		return 0;
	case NVRTX_SPACE_READ_ONLY:
		nvrtx_mmu_gr_entries_system_access(entries, pages, count, 0, 1);
		return 0;
	case NVRTX_SPACE_PRIVILEGED:
		nvrtx_mmu_gr_entries_system_access(entries, pages, count, 1, 0);
		return 0;
	case NVRTX_SPACE_PRIVILEGED_READ_ONLY:
		nvrtx_mmu_gr_entries_system_access(entries, pages, count, 1, 1);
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
		error = space_tables_make(gpu, space, va, pages);
		if (error == 0) {
			error = space_entries_write(gpu, space, va, entries, pages);
			if (error != 0)
				error = EBUSY;
		}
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
	int error;

	/* Writes the entries where the space keeps them. */
	if (space->table == NULL)
		error = space_entries_put_block(gpu, space, va, entries, pages);
	else
		error = space_entries_put_tables(gpu, space, va, entries, pages);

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

/* Writes a run of entries, or invalid ones (NULL), into tables that lie in one block in page order. */
static int
space_entries_put_block(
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

	/* Succeeded: the entries are in the tables. */
	return 0;
}

/*
 * Writes a run of entries, or invalid ones (NULL), into the tables of each
 * 2 MiB it reaches.  Entries are written only where every table is already
 * there (EINVAL otherwise, nothing written); invalid ones skip a 2 MiB
 * that never got a table, since nothing is mapped in it.
 */
static int
space_entries_put_tables(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint64_t va,
	const uint8_t *entries,
	uint64_t pages)
{
	const uint8_t *source;
	uint64_t done;
	uint64_t piece;
	uint64_t address;
	uint64_t index;
	uint64_t first;
	uint64_t last;
	size_t at;
	int inside;
	int error;

	/* The run lies where runs are mapped. */
	inside = space_range_inside(va, pages);
	if (!inside)
		return EINVAL;

	/* A run written has every table, checked before its first byte goes in. */
	first = (va - NVRTX_WORK_VA_BASE) / NVRTX_MMU_RANGE_BYTES;
	last = (va - NVRTX_WORK_VA_BASE + (pages - 1U) * NVRTX_GSP_PAGE_SIZE) / NVRTX_MMU_RANGE_BYTES;
	for (index = first; entries != NULL && index <= last; index++) {
		if (space->table[index] == 0U)
			return EINVAL;
	}

	/* Writes each table's part of the run. */
	for (done = 0U; done < pages; done += piece) {
		address = va + done * NVRTX_GSP_PAGE_SIZE;
		index = (address - NVRTX_WORK_VA_BASE) / NVRTX_MMU_RANGE_BYTES;
		at = nvrtx_mmu_pte_at(address);

		/* The part ends at the table's end or at the run's. */
		piece = NVRTX_MMU_RANGE_BYTES / NVRTX_GSP_PAGE_SIZE - at / 8U;
		if (piece > pages - done)
			piece = pages - done;

		/* No table: nothing is mapped there to clear. */
		if (space->table[index] == 0U)
			continue;

		/* The run's entries, or as many invalid ones (a table holds no more than are kept). */
		source = space_invalid_entries;
		if (entries != NULL)
			source = entries + done * 8U;
		error = nvrtx_vram_write(gpu, space->table[index] + at, source, (size_t)piece * 8U);
		if (error != 0)
			return error;
	}

	/* Succeeded: the entries are in the tables. */
	return 0;
}

/*
 * Reports whether pages from an address lie inside the part of a space's range
 * that runs and regions are mapped in: below it are the tables every space
 * shares and the driver's pages, above it the shader units' memory windows.
 */
static int
space_range_inside(
	uint64_t va,
	uint64_t pages)
{
	/* The first page lies in that part. */
	if (va < NVRTX_WORK_VA_USER || va >= NVRTX_WORK_VA_TOP)
		return 0;

	/* The run ends inside it too. */
	if (pages == 0U || pages > (NVRTX_WORK_VA_TOP - va) / NVRTX_GSP_PAGE_SIZE)
		return 0;

	/* The run is inside. */
	return 1;
}

/*
 * Gives every 2 MiB a run of pages reaches its own table, under the space's
 * lock.  Nothing to do for a space whose tables lie in one block.
 *
 * All the VRAM the run needs is taken before anything is written, and each
 * table is cleared before the directory above names it, so every entry the
 * GPU reads in it is one the driver wrote.  Returns EINVAL for pages
 * outside the part for runs, or ENOMEM; no page entry of the run has been written
 * then.
 */
static int
space_tables_make(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint64_t va,
	uint64_t pages)
{
	struct nvrtx_space_chunk *chunk;
	uint8_t entry[16];
	uint64_t first;
	uint64_t last;
	uint64_t index;
	uint64_t missing;
	uint64_t spare;
	uint64_t taken;
	uint64_t table;
	size_t at;
	int inside;
	int error;

	/* A space with its tables in one block has them all. */
	if (space->table == NULL)
		return 0;

	/* The run lies where runs are mapped. */
	inside = space_range_inside(va, pages);
	if (!inside)
		return EINVAL;

	/* Counts the 2 MiB the run reaches that have no table. */
	first = (va - NVRTX_WORK_VA_BASE) / NVRTX_MMU_RANGE_BYTES;
	last = (va - NVRTX_WORK_VA_BASE + (pages - 1U) * NVRTX_GSP_PAGE_SIZE) / NVRTX_MMU_RANGE_BYTES;
	missing = 0U;
	for (index = first; index <= last; index++) {
		if (space->table[index] == 0U)
			missing++;
	}

	/* Counts the tables the chunks have not given out yet. */
	spare = 0U;
	for (chunk = space->chunks; chunk != NULL; chunk = chunk->next)
		spare += SPACE_CHUNK_TABLES - chunk->used;

	/* Takes every chunk the run needs before anything is written; one taken stays for later runs. */
	while (spare < missing) {
		error = space_chunk_add(gpu, space);
		if (error != 0)
			return ENOMEM;
		spare += SPACE_CHUNK_TABLES;
	}

	/* Clears the tables the run is about to take. */
	for (taken = 0U; taken < missing; taken++) {
		table = space_table_spare(space, taken);
		error = nvrtx_vram_zero(gpu, table, NVRTX_GSP_PAGE_SIZE);
		if (error != 0)
			return ENOMEM;
	}

	/* Names each new table in the directory above it. */
	for (index = first; index <= last; index++) {
		if (space->table[index] != 0U)
			continue;

		/* Taken before it is named: a table the directory may name is not given out again. */
		table = space_table_take(space);
		nvrtx_mmu_space_dir0_entry(entry, table);
		at = nvrtx_mmu_space_dir0_at(NVRTX_WORK_VA_BASE, NVRTX_WORK_VA_BYTES, NVRTX_WORK_VA_BASE + index * NVRTX_MMU_RANGE_BYTES);
		error = nvrtx_vram_write(gpu, space->root + at, entry, sizeof(entry));
		if (error != 0)
			return ENOMEM;

		/* The 2 MiB has its table from now on. */
		space->table[index] = table;
	}

	/* Succeeded: every 2 MiB of the run has a table. */
	return 0;
}

/* Takes another chunk of VRAM for a space's tables; its tables are cleared as they are given out. */
static int
space_chunk_add(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space)
{
	struct nvrtx_space_chunk *chunk;
	int error;

	/* The record of the chunk. */
	chunk = kern_calloc(1U, sizeof(*chunk));
	if (chunk == NULL)
		return ENOMEM;

	/* Its VRAM. */
	error = nvrtx_bo_alloc(gpu, SPACE_CHUNK_BYTES, NVRTX_GSP_PAGE_SIZE, &chunk->bo);
	if (error != 0) {
		kern_free(chunk);
		return error;
	}

	/* Puts it at the head of the space's list. */
	chunk->next = space->chunks;
	space->chunks = chunk;

	/* Succeeded: the chunk has its tables to give. */
	return 0;
}

/* Reports the table that is index places after the next one the chunks give out; the space holds that many. */
static uint64_t
space_table_spare(
	const struct nvrtx_space *space,
	uint64_t index)
{
	const struct nvrtx_space_chunk *chunk;
	uint64_t left;

	/* Walks the chunks in the order they are taken from. */
	for (chunk = space->chunks; chunk != NULL; chunk = chunk->next) {
		left = SPACE_CHUNK_TABLES - chunk->used;
		if (index < left)
			return chunk->bo.vram + (chunk->used + index) * NVRTX_GSP_PAGE_SIZE;
		index -= left;
	}

	/* The space holds fewer: no table (0). */
	return 0U;
}

/* Takes the next table the chunks give out; the space holds one (the caller counted them). */
static uint64_t
space_table_take(
	struct nvrtx_space *space)
{
	struct nvrtx_space_chunk *chunk;
	uint64_t table;

	/* The first chunk with a table left, as space_table_spare() counts them. */
	for (chunk = space->chunks; chunk != NULL; chunk = chunk->next) {
		if (chunk->used < SPACE_CHUNK_TABLES)
			break;
	}

	/* The space holds none: no table (0). */
	if (chunk == NULL)
		return 0U;

	/* The chunk's next table is taken for good. */
	table = chunk->bo.vram + (uint64_t)chunk->used * NVRTX_GSP_PAGE_SIZE;
	chunk->used++;

	/* Succeeded: the table is the caller's. */
	return table;
}

/*
 * Takes the VRAM of a space's upper levels, names the shared tables in them
 * and writes them, in one piece, before the resource manager is told of the
 * root (it then writes its own range's entries into them).
 */
static int
space_directories_make(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space)
{
	uint8_t *image;
	uint64_t table;
	uint64_t va;
	size_t length;
	size_t index;
	size_t at;
	int error;

	/* The VRAM of the levels, one run. */
	length = nvrtx_mmu_space_directories_bytes(NVRTX_WORK_VA_BYTES);
	error = nvrtx_bo_alloc(gpu, length, NVRTX_GSP_PAGE_SIZE, &space->directories);
	if (error != 0)
		return error;
	space->directories_made = 1;
	space->root = space->directories.vram;

	/* The levels built in memory. */
	image = kern_malloc(length);
	if (image == NULL)
		return ENOMEM;
	error = nvrtx_mmu_space_directories(image, space->root, NVRTX_WORK_VA_BASE, NVRTX_WORK_VA_BYTES);

	/* The shared tables' names, and their places in the record so no run makes a table of its own there. */
	for (index = 0U; error == 0 && index < NVRTX_SPACE_SHARED_TABLES; index++) {
		table = gpu->work.shared.vram + index * NVRTX_GSP_PAGE_SIZE;
		va = NVRTX_WORK_VA_BASE + index * NVRTX_MMU_RANGE_BYTES;
		at = nvrtx_mmu_space_dir0_at(NVRTX_WORK_VA_BASE, NVRTX_WORK_VA_BYTES, va);
		nvrtx_mmu_space_dir0_entry(image + at, table);
		space->table[index] = table;
	}

	/* The whole image at once. */
	if (error == 0)
		error = nvrtx_vram_write(gpu, space->root, image, length);
	kern_free(image);
	if (error != 0)
		return error;

	/* Succeeded: the levels are in the VRAM. */
	return 0;
}

/*
 * Makes the resource manager's object of a space, gives it the root and drops
 * any translation the GPU kept under that address.  A call that got no
 * answer may still be carried out: the space is stuck then, and also once
 * the object could not be freed or the drop did not end.
 *
 * Procedure referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/vmm.c
 * (r535_mmu_vaspace_new).
 */
static int
space_register(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space)
{
	uint8_t params[NVRTX_SPACE_PARAMS_BYTES];
	const uint8_t *reply;
	size_t reply_length;
	int freed;
	int error;

	/* A space the driver owns, as the work space. */
	nvrtx_space_params(params);
	error = nvrtx_rm_allocate(gpu, NVRTX_HANDLE_DEVICE, space->handle, NVRTX_CLASS_SPACE, params, sizeof(params));
	if (error == ETIMEDOUT)
		space->stuck = 1;
	if (error != 0)
		return error;
	space->space_made = 1;

	/* The root. */
	nvrtx_pdir_params(params, space->root, space->handle);
	error = nvrtx_rm_control(gpu, NVRTX_HANDLE_CLIENT, NVRTX_HANDLE_DEVICE, NVRTX_CTL_SET_PAGE_DIRECTORY, params, NVRTX_PDIR_PARAMS_BYTES, &reply, &reply_length);
	if (error != 0) {
		/* A root refused leaves an object to free; one not answered may have been taken. */
		freed = ETIMEDOUT;
		if (error != ETIMEDOUT)
			freed = nvrtx_rm_free(gpu, space->handle);
		if (freed != 0)
			space->stuck = 1;
		if (freed == 0)
			space->space_made = 0;
		return error;
	}
	space->root_set = 1;

	/* Drops any stale translation under the root. */
	error = nvrtx_flush_tlb(gpu, space->root);
	if (error != 0) {
		space->stuck = 1;
		return error;
	}

	/* Succeeded: the space maps its tables. */
	return 0;
}

/*
 * Takes the root back from the resource manager, frees the object and drops
 * the translations under the root.  Returns the first call's error.
 *
 * Procedure referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/vmm.c
 * (r535_mmu_vaspace_del).
 */
static int
space_unregister(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space)
{
	uint8_t params[NVRTX_UNPDIR_PARAMS_BYTES];
	const uint8_t *reply;
	size_t reply_length;
	int error;

	/* The root. */
	if (space->root_set != 0) {
		kern_memset(params, 0, sizeof(params));
		nvrtx_put32(params, 0U, space->handle);
		error = nvrtx_rm_control(gpu, NVRTX_HANDLE_CLIENT, NVRTX_HANDLE_DEVICE, NVRTX_CTL_UNSET_PAGE_DIRECTORY, params, sizeof(params), &reply, &reply_length);
		if (error != 0)
			return error;
		space->root_set = 0;
	}

	/* The object. */
	if (space->space_made != 0) {
		error = nvrtx_rm_free(gpu, space->handle);
		if (error != 0)
			return error;
		space->space_made = 0;
	}

	/* The translations, while the levels are still the space's. */
	error = nvrtx_flush_tlb(gpu, space->root);
	if (error != 0)
		return error;

	/* Succeeded: nothing reads the space's tables. */
	return 0;
}

/*
 * Gives back the VRAM and the records of a space nothing reads: its chunks
 * (never the tables the record names, some of which are shared), its upper
 * levels, the record of its tables and its address records.
 */
static void
space_release(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space)
{
	struct nvrtx_space_chunk *chunk;
	struct nvrtx_space_chunk *next;

	/* Every chunk the tables of the space's own were cut from. */
	for (chunk = space->chunks; chunk != NULL; chunk = next) {
		next = chunk->next;
		nvrtx_bo_free(gpu, &chunk->bo);
		kern_free(chunk);
	}
	space->chunks = NULL;

	/* The upper levels. */
	if (space->directories_made != 0) {
		nvrtx_bo_free(gpu, &space->directories);
		space->directories_made = 0;
	}

	/* The record of the tables and the address records. */
	kern_free(space->table);
	space->table = NULL;
	space->root = 0U;
	nvrtx_space_fini(gpu, space);
}
