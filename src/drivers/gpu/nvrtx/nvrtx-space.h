/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The address spaces of the GPU: the entries of a space's tables and the
 * addresses handed out in it (space.c).
 */

#ifndef DRIVERS_GPU_NVRTX_SPACE_H
#define DRIVERS_GPU_NVRTX_SPACE_H

#include <stdint.h>

#include <drivers/kapi/lock.h>

#include "drivers/gpu/nvrtx/nvrtx-gsp.h"
#include "drivers/gpu/nvrtx/nvrtx-mem.h"
#include "drivers/gpu/nvrtx/nvrtx-work.h"

struct nvrtx_gpu;
struct nvrtx_space_chunk;

/* The 2 MiB stretches of a space's range, each with a table of its own in a space that makes them as they are needed. */
#define NVRTX_SPACE_TABLES		((size_t)(NVRTX_WORK_VA_BYTES / NVRTX_MMU_RANGE_BYTES))

/*
 * The first of them, up to the driver's pages: the tables of the graphics
 * context's global buffers, which the driver makes once and every space with
 * tables of its own names.
 */
#define NVRTX_SPACE_SHARED_TABLES	((size_t)((NVRTX_WORK_VA_DRIVER - NVRTX_WORK_VA_BASE) / NVRTX_MMU_RANGE_BYTES))

/*
 * One address space of the GPU and what is mapped in it.  The driver's
 * (struct nvrtx_work_state) is made once at the start and lasts until the
 * stop.  table is NULL for it: its tables lie in one block in page order.
 *
 * A space with table set has the upper levels at root and a table of its
 * own for each 2 MiB, made the first time a run reaches that 2 MiB and kept
 * as long as the space.  table is an array of NVRTX_SPACE_TABLES VRAM
 * addresses, 0 where there is none yet, and chunks the VRAM the tables are
 * cut from.  The first NVRTX_SPACE_SHARED_TABLES of them are the driver's
 * and outlast the space.  directories is the VRAM of its upper levels
 * (directories_made while it has it).  mapped_pages counts the pages that
 * maps and reserves hold and unmaps have not given back: the space is not
 * closed while it is not zero.
 *
 * lock serializes the entries, the tables, the chunks, the heap, the count
 * of the full marks and stuck.  va hands out the addresses of the runs and
 * of the channels' regions.  handle is the resource manager's object and
 * root the VRAM address of the top level of the space's tables.  ready is
 * set while new mappings are taken: from the first fence of the driver's
 * channel until the stop.  stuck is set, under lock, once a TLB invalidate
 * of the space did not end: what the GPU holds may no longer match the
 * tables, so nothing new is mapped from then on.
 */
struct nvrtx_space {
	struct mutex lock;
	uint32_t handle;
	uint64_t root;
	uint64_t *table;
	struct nvrtx_space_chunk *chunks;
	struct nvrtx_bo directories;
	struct nvrtx_heap va;
	uint64_t mapped_pages;
	uint32_t va_full_marks;
	int directories_made;
	int space_made;
	int root_set;
	int ready;
	int stuck;
};

/* How the GPU reaches the pages of a run. */
enum nvrtx_space_access {
	NVRTX_SPACE_WRITE = 0,			/* neither privileged nor read-only */
	NVRTX_SPACE_READ_ONLY,			/* read-only, not privileged: what only the CPU writes */
	NVRTX_SPACE_PRIVILEGED,			/* privileged: context buffers */
	NVRTX_SPACE_PRIVILEGED_READ_ONLY	/* privileged and read-only: the access map */
};

/*
 * The map and fill calls return EBUSY once entries were being written and
 * did not all take, or the drop of the old translations did not end: the
 * run may be reachable, so its memory stays taken until the GPU is started
 * again.  After any other error (ENOMEM, ENOSPC, EINVAL, ENODEV) no page
 * entry of the run was written and the memory may be given back.  An unmap
 * that returns 0 lets the memory be given back; after any other return it
 * stays taken.
 */
/*
 * Makes a space with tables of its own in the zeroed record, under the
 * resource manager's object handle; the shared tables must be made.  On a
 * failure nothing is left behind, unless directories_made stays set: the
 * GPU or the resource manager may still use the space, so the record and all
 * it holds stay until the GPU is started again.
 *
 * The close needs every run and channel of the space gone first (the fill
 * and remap calls are not refused by it).  It returns 0 once the space's
 * memory is given back and the record may be freed, and EBUSY when the space
 * still holds a mapping or a call failed: it then stays as it is for good.
 */
int nvrtx_space_open(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint32_t handle);
int nvrtx_space_close(struct nvrtx_gpu *gpu, struct nvrtx_space *space);

void nvrtx_space_fini(struct nvrtx_gpu *gpu, struct nvrtx_space *space);
int nvrtx_space_map_vram(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t physical, uint64_t bytes, enum nvrtx_space_access access, uint64_t *va);
int nvrtx_space_map_system(struct nvrtx_gpu *gpu, struct nvrtx_space *space, const uint64_t *pages, uint64_t count, enum nvrtx_space_access access, uint64_t *va);
int nvrtx_space_unmap(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, uint64_t bytes);
int nvrtx_space_remap_vram(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, uint64_t physical, uint64_t bytes, uint32_t kind);

/* A channel's region: aligned addresses taken with nothing mapped, then runs of entries put inside them; the unmap gives all of it back. */
int nvrtx_space_reserve(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t bytes, uint64_t align, uint64_t *va);
int nvrtx_space_fill_vram(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, uint64_t physical, uint64_t bytes, enum nvrtx_space_access access);
int nvrtx_space_fill_system(struct nvrtx_gpu *gpu, struct nvrtx_space *space, uint64_t va, const uint64_t *pages, uint64_t count, enum nvrtx_space_access access);

#endif
