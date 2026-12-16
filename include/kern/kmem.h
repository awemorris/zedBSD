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
