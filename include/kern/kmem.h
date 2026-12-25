/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Kernel memory allocation
 */

#ifndef KERN_KERN_KMEM_H
#define KERN_KERN_KMEM_H

#include <stddef.h>

void *
kern_malloc(
	size_t size);

void *
kern_calloc(
	size_t count,
	size_t size);

void
kern_free(
	void *pointer);

/*
 * Sets memory aside for the large allocations of the kernel (kern_malloc()
 * and kern_calloc() of two pages or more), which are one physical run each:
 * one that finds no free run long enough comes from the reserve.  A driver
 * whose work needs long runs late, on a machine whose memory may be broken
 * up by then, calls it once at its start.  Without a call nothing is set
 * aside and such an allocation fails.
 *
 * The reserve is not the calling driver's own: any caller's large allocation
 * may take from it, one that is kept for long too, and holds its part until
 * it is freed.
 *
 * Input: size, the reserve's bytes, at least two pages.
 * Output: 0 on success; the reserve is kept for the life of the kernel.
 * Precondition: thread context or the boot; no spinlock held.
 * Errors: EINVAL for a size below two pages; ENOMEM when there is no run of
 * that size; EBUSY when there is a reserve already.  On failure nothing is
 * set aside.
 * Untrusted input: none.
 */
int
kern_memory_reserve(
	size_t size);

#ifndef KERN_HEADER_DRIVER_ONLY
/*
 * Allocates kernel memory for the work of an I/O token, out of the token's
 * memory when there is one, and as kern_malloc() otherwise.  Memory it gives
 * is freed with kern_free().
 */
struct vm_io_token;

void *
kern_malloc_io(
	struct vm_io_token *token,
	size_t size);

/* The heap's report, which only the kernel reads. */

struct kern_memory_stats {
	size_t heap_fixed;
	size_t heap_current;
	size_t heap_peak;
	size_t heap_largest_free;
	size_t heap_largest_failed;
	size_t image_bytes;
};

void
kern_memory_get_stats(
	struct kern_memory_stats *stats);
#endif

#endif
