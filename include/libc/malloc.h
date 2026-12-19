/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The allocator's header of the BSD and GNU libraries, which is not in
 * POSIX: the functions of <stdlib.h>, and three more.
 *
 * memalign() allocates a block at an address that is a multiple of a power
 * of two (posix_memalign() and aligned_alloc() are the standard ways), and
 * malloc_usable_size() reports how many bytes of a block its owner may
 * use, at least the size it asked for.  A block from either is freed with
 * free().  mallinfo2() reports the allocator's totals.
 */

#ifndef LIBC_MALLOC_H
#define LIBC_MALLOC_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdlib.h>

/*
 * The allocator's totals (the GNU library's mallinfo2): arena, the bytes
 * the allocator took from the system for its heap and for the mappings of
 * small blocks; uordblks, the bytes handed out and not freed (the sizes
 * asked for), apart from the large blocks; fordblks, arena less uordblks;
 * hblks and hblkhd, the mappings taken for one large block each and their
 * bytes, so that uordblks and hblkhd together are every byte handed out and
 * more.  The other fields are zero.  A thread's cache of small blocks gives
 * its count to the totals when it next takes the allocator's lock, so
 * uordblks may lag a little.
 */
struct mallinfo2 {
	size_t arena;
	size_t ordblks;
	size_t smblks;
	size_t hblks;
	size_t hblkhd;
	size_t usmblks;
	size_t fsmblks;
	size_t uordblks;
	size_t fordblks;
	size_t keepcost;
};

void *memalign(size_t alignment, size_t size);
size_t malloc_usable_size(void *pointer);
struct mallinfo2 mallinfo2(void);

#ifdef __cplusplus
}
#endif

#endif
