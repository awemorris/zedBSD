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

#include "drivers/gpu/nvrtx/nvrtx-mem.h"

struct nvrtx_gpu;

/*
 * One address space of the GPU and what is mapped in it.  The driver's
 * (struct nvrtx_work_state) is made once at the start and lasts until the
 * stop.
 *
 * lock serializes the entries, the heap, the count of the full marks and
 * stuck.  va hands out the addresses of the runs and of the channels'
 * regions.  handle is the resource manager's object and root the VRAM
 * address of the top level of the space's tables.  ready is set while new
 * mappings are taken: from the first fence of the driver's channel until
 * the stop.  stuck is set, under lock, once a TLB invalidate of the space
 * did not end: what the GPU holds may no longer match the tables, so
 * nothing new is mapped from then on.
 */
struct nvrtx_space {
	struct mutex lock;
	uint32_t handle;
	uint64_t root;
	struct nvrtx_heap va;
	uint32_t va_full_marks;
	int space_made;
	int root_set;
	int ready;
	int stuck;
};

/* How the GPU reaches the pages of a run. */
enum nvrtx_space_access {
	NVRTX_SPACE_WRITE = 0,			/* neither privileged nor read-only */
	NVRTX_SPACE_PRIVILEGED,			/* privileged: context buffers */
	NVRTX_SPACE_PRIVILEGED_READ_ONLY	/* privileged and read-only: the access map */
};

/*
 * The map and fill calls return EBUSY once entries were being written and
 * did not all take, or the drop of the old translations did not end: the
 * run may be reachable, so its memory stays taken until the GPU is started
 * again.  After any other error (ENOMEM, ENOSPC, EINVAL, ENODEV) no entry
 * was written and the memory may be given back.  An unmap that returns 0
 * lets the memory be given back; after any other return it stays taken.
 */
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
