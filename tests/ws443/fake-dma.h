/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A fake of the coherent DMA allocator the stream code takes its buffer
 * descriptor lists from.
 *
 * A buffer is aligned host memory filled with a pattern, and its bus address
 * is its host address, so a test can read what the driver wrote.  The fake
 * counts the buffers that were not given back, remembers the alignment of
 * the last request and can be made to fail.
 */

#ifndef ACE_TEST_FAKE_DMA_H
#define ACE_TEST_FAKE_DMA_H

#include <stddef.h>

/*
 * Forgets the counts and any failure that was set up.  The buffers that are
 * still allocated stay allocated.
 */
void
fake_dma_reset(void);

/*
 * Makes the next count allocations fail with ENOMEM.
 */
void
fake_dma_fail(
	unsigned count);

/*
 * The number of buffers allocated and not freed, the number of allocations
 * since the reset, and the alignment the last allocation asked for.
 */
unsigned
fake_dma_live(void);

unsigned
fake_dma_allocs(void);

size_t
fake_dma_last_alignment(void);

#endif
