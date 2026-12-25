/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The run of low RAM the VideoCore driver sets aside at boot, from which
 * buffer.c takes a placement once the machine's own allocator has none left.
 */
#ifndef KERN_DRIVERS_GPU_BCM2711_BUFFER_POOL_H
#define KERN_DRIVERS_GPU_BCM2711_BUFFER_POOL_H

#include <stddef.h>
#include <stdint.h>
#include <drivers/kapi/pmem.h>

/* What the pool holds, for the log: every size in bytes. */
struct bcm2711_buffer_pool_state {
	uint64_t bytes;
	uint64_t used;
	uint64_t peak;
	uint64_t longest;
};

void bcm2711_buffer_pool_start(void);
int bcm2711_buffer_pool_take(size_t bytes, size_t alignment, uint64_t limit, struct kern_pmem *run);
int bcm2711_buffer_pool_give(struct kern_pmem *run);
void bcm2711_buffer_pool_state(struct bcm2711_buffer_pool_state *state);

/* Records the bytes the renderer's texture snapshots hold, which hw.gpu.v3d.pool reports beside the pool. */
void bcm2711_buffer_pool_snapshots(uint64_t bytes);

#endif
