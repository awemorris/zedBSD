/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake coherent DMA allocator; see fake-dma.h.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/generic/dma.h>
#include <uapi/errno.h>

#include "fake-dma.h"
#include "fake-kern.h"

/* How many allocations are still to fail, and the counts a test reads. */
static unsigned dma_fail_count;
static unsigned dma_live_count;
static unsigned dma_alloc_count;
static size_t dma_alignment;

void
fake_dma_reset(void)
{
	dma_fail_count = 0;
	dma_alloc_count = 0;
	dma_alignment = 0;
}

void
fake_dma_fail(
	unsigned count)
{
	dma_fail_count = count;
}

unsigned
fake_dma_live(void)
{
	return dma_live_count;
}

unsigned
fake_dma_allocs(void)
{
	return dma_alloc_count;
}

size_t
fake_dma_last_alignment(void)
{
	return dma_alignment;
}

/* Fakes the DMA allocator: aligned host memory filled with a pattern. */
int
drv_dma_alloc_coherent(
	struct drv_dma_device *device,
	size_t size,
	size_t alignment,
	struct drv_dma_buffer *buffer)
{
	void *memory;

	(void)device;
	if (dma_fail_count != 0) {
		dma_fail_count--;
		return ENOMEM;
	}
	if (alignment < sizeof(void *))
		alignment = sizeof(void *);
	if (posix_memalign(&memory, alignment, size) != 0)
		return ENOMEM;
	memset(memory, 0xa5, size);
	memset(buffer, 0, sizeof(*buffer));
	buffer->address = memory;
	buffer->device_address = (uint64_t)(uintptr_t)memory;
	buffer->size = size;
	dma_live_count++;
	dma_alloc_count++;
	dma_alignment = alignment;
	return 0;
}

/* Fakes the DMA free: the memory goes back. */
void
drv_dma_free_coherent(
	struct drv_dma_device *device,
	struct drv_dma_buffer *buffer)
{
	(void)device;
	if (buffer->address == NULL) {
		fake_fail(__FILE__, __LINE__, "free of no memory");
		return;
	}
	free(buffer->address);
	memset(buffer, 0, sizeof(*buffer));
	dma_live_count--;
}
