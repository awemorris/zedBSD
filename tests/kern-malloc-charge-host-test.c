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
 *  - kern_calloc() clears and counts the same way;
 *  - without kern_memory_reserve() a large allocation the HAL has no run for
 *    fails; with the reserve set aside such an allocation comes from it,
 *    changes no book, and goes back to it; a short request, a refusal of the
 *    floor and the HAL's own allocations do not use it;
 *  - the first block of the reserve and its first refusal are logged once
 *    each, outside the heap's lock;
 *  - a second release of a block of the reserve, a pointer into the middle
 *    of one and an unknown pointer stop the kernel, outside the heap's lock.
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
int fork(void);
int waitpid(int, int *, int);
void _exit(int);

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

/* The reserve the tests set aside. */
#define RESERVE_BYTES (8U * 1024U * 1024U)

/* The books. */
static long books_pinned;
static long books_inflight;
static long books_freed_plain;
static unsigned long books_takes;
static unsigned long books_cancels;
static int books_refuse;

/* How many lines the kernel logged. */
static unsigned log_lines;

/* The exit status of a child that stops where it should, once it expects to. */
#define FATAL_STATUS 42
static bool fatal_expected;

void
hal_fatal(const char *file, int line, const char *message)
{
	if (fatal_expected && atomic_load_acquire(&kernel_heap_lock) == 0U)
		_exit(FATAL_STATUS);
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

void
kern_logf(const char *format, ...)
{
	CHECK(atomic_load_acquire(&kernel_heap_lock) == 0U);
	log_lines++;
	(void)format;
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

/* Tells whether a pointer lies in the reserve. */
static bool
in_reserve(const void *pointer)
{
	return (const uint8_t *)pointer >= kernel_reserve.begin &&
	    (const uint8_t *)pointer < kernel_reserve.end;
}

/* Without a call of kern_memory_reserve() a large allocation fails and changes nothing, as on a machine without a reserve. */
static void
test_reserve_absent(void)
{
	unsigned long calls;

	calls = hal_alloc_calls;
	hal_refuse = 1;
	CHECK(kern_malloc(800000U) == NULL);
	CHECK(kern_calloc(1U, 800000U) == NULL);
	hal_refuse = 0;
	CHECK(hal_alloc_calls == calls + 2);
	CHECK(kernel_reserve.first == NULL && kernel_reserve.begin == NULL);
	CHECK(log_lines == 0);
	CHECK(books_pinned == 0 && books_inflight == 0 && hal_live == 0);
}

/* The call that sets the reserve aside, and its refusals. */
static void
test_reserve_set(void)
{
	/* Too small a size, and a machine without a run of the size: no reserve, nothing counted. */
	CHECK(kern_memory_reserve(2U * KERN_PAGE_SIZE - 1U) == EINVAL);
	hal_refuse = 1;
	CHECK(kern_memory_reserve(RESERVE_BYTES) == ENOMEM);
	hal_refuse = 0;
	CHECK(kernel_reserve.first == NULL);
	CHECK(books_pinned == 0 && hal_live == 0);

	/* The reserve, counted once with its header. */
	CHECK(kern_memory_reserve(RESERVE_BYTES) == 0);
	CHECK((size_t)(kernel_reserve.end - kernel_reserve.begin) == RESERVE_BYTES);
	CHECK(books_pinned == (long)(RESERVE_BYTES / KERN_PAGE_SIZE) + 1);
	CHECK(books_inflight == 0 && hal_live == 1);

	/* A second call leaves the first reserve and gives its own memory back, also while the first has a block out. */
	CHECK(kern_memory_reserve(RESERVE_BYTES) == EBUSY);
	CHECK((size_t)(kernel_reserve.end - kernel_reserve.begin) == RESERVE_BYTES);
	CHECK(books_pinned == (long)(RESERVE_BYTES / KERN_PAGE_SIZE) + 1);
	CHECK(books_inflight == 0 && hal_live == 1);
}

/* Allocations while the HAL has no long run left. */
static void
test_reserve_use(void)
{
	unsigned char *blocks[16];
	unsigned char *block;
	size_t index;
	long pinned;
	long live;
	unsigned count;

	pinned = books_pinned;
	live = hal_live;

	/* With a run to be had the reserve is left alone. */
	block = kern_malloc(4U * KERN_PAGE_SIZE);
	CHECK(block != NULL && !in_reserve(block));
	kern_free(block);
	CHECK(kernel_reserve.current_bytes == 0);

	/* Without one the reserve gives a cleared, aligned block and no book moves. */
	hal_refuse = 1;
	block = kern_malloc(800000U);
	CHECK(block != NULL && in_reserve(block));
	CHECK(log_lines == 1);
	kern_memset(block, 0xa5, 800000U);
	kern_free(block);
	block = kern_calloc(1U, 800000U);
	CHECK(block != NULL && in_reserve(block));
	for (index = 0; index < 800000U; index++)
		CHECK(block[index] == 0);
	CHECK(((uintptr_t)block & 63U) == 0);
	CHECK(books_pinned == pinned && books_inflight == 0);
	CHECK(books_freed_plain == 6 && hal_live == live);

	/* Two blocks of odd sizes share no cache line, and neither do their headers. */
	blocks[0] = kern_malloc(2U * KERN_PAGE_SIZE + 1U);
	blocks[1] = kern_malloc(3U * KERN_PAGE_SIZE + 17U);
	CHECK(in_reserve(blocks[0]) && in_reserve(blocks[1]));
	CHECK(((uintptr_t)blocks[0] & 63U) == 0 && ((uintptr_t)blocks[1] & 63U) == 0);
	kern_free(blocks[0]);
	kern_free(blocks[1]);
	kern_free(block);

	/* The floor's refusal, a short request and the HAL's own do not reach it. */
	books_refuse = 1;
	CHECK(kern_malloc(4U * KERN_PAGE_SIZE) == NULL);
	books_refuse = 0;
	CHECK(kern_malloc(KERN_PAGE_SIZE) == NULL);
	CHECK(kernel_alloc(5U * KERN_PAGE_SIZE) == NULL);
	CHECK(kernel_reserve.current_bytes == 0);

	/* A full reserve fails the next request, and all of it comes back as one block. */
	for (count = 0; count < 16U; count++) {
		blocks[count] = kern_malloc(1024U * 1024U);
		if (blocks[count] == NULL)
			break;
	}
	CHECK(count == 7U);
	CHECK(log_lines == 2);

	/* The first block given back is there for the next request, while the rest stay out. */
	count--;
	kern_free(blocks[count]);
	blocks[count] = kern_malloc(1024U * 1024U);
	CHECK(blocks[count] != NULL && in_reserve(blocks[count]));
	CHECK(kern_malloc(1024U * 1024U) == NULL);
	count++;
	while (count > 0) {
		count--;
		kern_free(blocks[count]);
	}
	CHECK(kernel_reserve.current_bytes == 0 && kernel_reserve.errors == 0);
	CHECK(kernel_reserve.first->next_physical == NULL);
	CHECK(books_pinned == pinned && books_inflight == 0);

	/* Used up and given back, it serves its longest request again. */
	block = kern_malloc(7U * 1024U * 1024U);
	CHECK(block != NULL && in_reserve(block));
	kern_free(block);

	/* A block of the reserve is found also after the HAL has runs again. */
	block = kern_malloc(800000U);
	hal_refuse = 0;
	CHECK(in_reserve(block));
	kern_free(block);
	CHECK(kernel_reserve.current_bytes == 0);
	CHECK(books_pinned == pinned && hal_live == live);
}

/* Releases a pointer in a child; tells whether the kernel stopped for it. */
static bool
free_is_fatal(void *pointer, void *second)
{
	int child;
	int status;

	fflush(NULL);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		fatal_expected = true;
		kern_free(pointer);
		if (second != NULL)
			kern_free(second);
		_exit(0);
	}
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(status == 0 || status == FATAL_STATUS << 8);
	return status != 0;
}

/* Releases that are no allocation's. */
static void
test_reserve_invalid(void)
{
	uint8_t *block;

	hal_refuse = 1;
	block = kern_malloc(4U * KERN_PAGE_SIZE);
	hal_refuse = 0;
	CHECK(in_reserve(block));

	/* One release is good; the second one, and a pointer into the block, are not. */
	CHECK(!free_is_fatal(block, NULL));
	CHECK(free_is_fatal(block, block));
	CHECK(free_is_fatal(block + 16, NULL));
	CHECK(free_is_fatal(block + KERN_PAGE_SIZE, NULL));

	/* The same stop as an unknown pointer's. */
	CHECK(free_is_fatal(&fatal_expected, NULL));

	kern_free(block);
	CHECK(kernel_reserve.errors == 0 && kernel_reserve.current_bytes == 0);
}

int
main(void)
{
	test_charged();
	test_failures();
	test_others();
	CHECK(hal_live == 0);
	test_reserve_absent();
	test_reserve_set();
	test_reserve_use();
	CHECK(log_lines == 2);
	test_reserve_invalid();
	CHECK(hal_live == 1);
	printf("kern-malloc-charge-host-test: PASS\n");
	return 0;
}
