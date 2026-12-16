/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the large allocations of the kernel the way kern_malloc() and
 * kern_free() make them, on the host.
 *
 * src/kern/heap.c and src/kern/entry.c are included into this file as they
 * are built; the HAL's pool is host memory, and the kernel helpers of
 * vm-phys that count and claim the memory are stubs that keep a book.
 *
 * It checks that
 *  - a large kern_malloc() counts its whole pages as kernel memory, claims
 *    them, and settles the claim once the HAL has given the run;
 *  - a refusal of the floor returns NULL without a HAL call, and a HAL
 *    failure cancels the claim;
 *  - kern_free() gives back what the allocation counted (the pages in its
 *    header), whatever the size, and notes nothing plain;
 *  - kernel_alloc() (the HAL's own allocation) counts nothing, and
 *    kernel_free() of it notes the pages freed without touching the count;
 *  - kern_malloc_io() without a token is kern_malloc();
 *  - kern_calloc() clears and counts the same way.
 *
 * Build and run through tests/kern-malloc-charge-host-test.sh.  The last line
 * is "kern-malloc-charge-host-test: PASS".
 */

#include "../src/kern/heap.c"
#include "../src/kern/entry.c"

#include <stdio.h>
#include <errno.h>

void abort(void);
void *aligned_alloc(unsigned long, unsigned long);
void free(void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The HAL's pool. */
static long hal_live;
static int hal_refuse;
static unsigned long hal_alloc_calls;

/* The books. */
static long books_pinned;
static long books_inflight;
static long books_freed_plain;
static unsigned long books_takes;
static unsigned long books_cancels;
static int books_refuse;

void
hal_fatal(const char *file, int line, const char *message)
{
	printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
}

int
hal_pmem_alloc(size_t size, size_t alignment, hal_physaddr_t *address)
{
	void *memory;

	hal_alloc_calls++;
	if (hal_refuse)
		return HAL_ERR_NOMEM;
	memory = aligned_alloc(alignment, (size + alignment - 1U) / alignment * alignment);
	if (memory == NULL)
		return HAL_ERR_NOMEM;
	hal_live++;
	*address = (hal_physaddr_t)(uintptr_t)memory;
	return HAL_OK;
}

int
hal_pmem_free(hal_physaddr_t *address, size_t size)
{
	(void)size;
	hal_live--;
	free((void *)(uintptr_t)*address);
	*address = 0;
	return HAL_OK;
}

void *
hal_pmem_to_kernel(hal_physaddr_t address)
{
	return (void *)(uintptr_t)address;
}

bool
hal_irq_disable(void)
{
	return false;
}

void
hal_irq_enable(void)
{
}

int
hal_printf(const char *format, ...)
{
	(void)format;
	return 0;
}

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	(void)lock;
	return 0;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)lock;
	(void)irq;
}

int
vm_phys_kernel_take(size_t pages)
{
	if (books_refuse)
		return ENOMEM;
	books_takes++;
	books_pinned += (long)pages;
	books_inflight += (long)pages;
	return 0;
}

void
vm_phys_kernel_settle(size_t pages)
{
	books_inflight -= (long)pages;
}

void
vm_phys_kernel_cancel(size_t pages)
{
	books_cancels++;
	books_inflight -= (long)pages;
	books_pinned -= (long)pages;
}

void
vm_phys_kernel_freed(size_t pages)
{
	books_pinned -= (long)pages;
}

void
vm_phys_freed(size_t pages)
{
	books_freed_plain += (long)pages;
}

/* Large allocations of a few sizes: counted by whole pages including the header. */
static void
test_charged(void)
{
	static const size_t sizes[] = {
		2U * KERN_PAGE_SIZE,
		3U * KERN_PAGE_SIZE + 5U,
		16U * KERN_PAGE_SIZE
	};
	void *blocks[3];
	size_t pages;
	long expect;
	unsigned index;

	/* Each block counts the pages of its size and the header. */
	expect = 0;
	for (index = 0; index < 3; index++) {
		blocks[index] = kern_malloc(sizes[index]);
		CHECK(blocks[index] != NULL);
		pages = (sizes[index] + KERNEL_LARGE_HEADER + KERN_PAGE_SIZE - 1U) / KERN_PAGE_SIZE;
		expect += (long)pages;
		CHECK(books_pinned == expect);
		CHECK(books_inflight == 0);
	}
	CHECK(books_takes == 3);
	CHECK(hal_live == 3);

	/* Freeing them in another order gives back each block's own count. */
	kern_free(blocks[1]);
	pages = (sizes[1] + KERNEL_LARGE_HEADER + KERN_PAGE_SIZE - 1U) / KERN_PAGE_SIZE;
	expect -= (long)pages;
	CHECK(books_pinned == expect);
	kern_free(blocks[2]);
	kern_free(blocks[0]);
	CHECK(books_pinned == 0);
	CHECK(books_freed_plain == 0);
	CHECK(hal_live == 0);
}

/* A refusal, and a HAL failure. */
static void
test_failures(void)
{
	unsigned long calls;
	unsigned long cancels;
	void *block;

	/* The floor refuses: nothing is asked of the HAL. */
	calls = hal_alloc_calls;
	books_refuse = 1;
	CHECK(kern_malloc(4U * KERN_PAGE_SIZE) == NULL);
	CHECK(hal_alloc_calls == calls);
	books_refuse = 0;
	CHECK(books_pinned == 0 && books_inflight == 0);

	/* The HAL fails: the claim is cancelled and nothing stays counted. */
	cancels = books_cancels;
	hal_refuse = 1;
	CHECK(kern_malloc(4U * KERN_PAGE_SIZE) == NULL);
	hal_refuse = 0;
	CHECK(books_cancels == cancels + 1);
	CHECK(books_pinned == 0 && books_inflight == 0);

	/* A refusal does not break the next allocation. */
	block = kern_malloc(4U * KERN_PAGE_SIZE);
	CHECK(block != NULL);
	kern_free(block);
	CHECK(books_pinned == 0);
}

/* The HAL's allocations, kern_calloc() and the token form. */
static void
test_others(void)
{
	unsigned char *block;
	void *hal_block;
	long plain;
	size_t index;

	/* kernel_alloc() counts nothing, and its free notes the pages plain. */
	plain = books_freed_plain;
	hal_block = kernel_alloc(5U * KERN_PAGE_SIZE);
	CHECK(hal_block != NULL);
	CHECK(books_pinned == 0 && books_inflight == 0);
	kernel_free(hal_block);
	CHECK(books_pinned == 0);
	CHECK(books_freed_plain == plain + 6);
	CHECK(hal_live == 0);

	/* kern_calloc() clears and counts as kern_malloc() does. */
	block = kern_calloc(4U, 2U * KERN_PAGE_SIZE);
	CHECK(block != NULL);
	for (index = 0; index < 8U * KERN_PAGE_SIZE; index++)
		CHECK(block[index] == 0);
	CHECK(books_pinned == 9);
	kern_free(block);
	CHECK(books_pinned == 0);

	/* Without a token the I/O form is the ordinary one. */
	block = kern_malloc_io(NULL, 2U * KERN_PAGE_SIZE);
	CHECK(block != NULL);
	CHECK(books_pinned == 3);
	kern_free(block);
	CHECK(books_pinned == 0);
	CHECK(books_freed_plain == plain + 6);
}

int
main(void)
{
	test_charged();
	test_failures();
	test_others();
	CHECK(hal_live == 0);
	printf("kern-malloc-charge-host-test: PASS\n");
	return 0;
}
