/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the release of a non-coherent coherent allocation in
 * src/drivers/generic/dma.c, which is compiled here unchanged.  The kernel
 * calls around it are stand-ins; the uncached window hands out the lowest
 * free address again, as the arm64 window does.
 *
 * It checks that a free whose physical release fails after the uncached
 * view was removed keeps the allocation retryable, and that the retry
 * removes the view no more than once: the address it held is by then
 * another allocation's view, which must stay mapped.
 *
 * Run through tests/generic-dma-view-release-host-test.sh.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/generic/dma.h>
#include <kern/cache-memory.h>
#include <kern/io-stats.h>
#include <kern/lock.h>
#include <kern/panic.h>
#include <kern/pmem.h>

#define WINDOW_SLOTS	4U
#define WINDOW_BASE	((uintptr_t)0x100000U)
#define PAGE		4096U

static int failures;

/* One slot per window page: 1 while a view holds it. */
static int slot_mapped[WINDOW_SLOTS];
static unsigned unmap_calls[WINDOW_SLOTS];
static unsigned unmap_refused;
static int free_failures;
static unsigned free_calls;
static kern_physaddr_t next_paddr = 0x40000000U;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL line %d: %s\n", __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

void *kern_malloc(size_t size) { return malloc(size); }
void kern_free(void *pointer) { free(pointer); }
void kern_fatal(const char *file, int line, const char *message)
{
	printf("FAIL fatal %s:%d %s\n", file, line, message);
	exit(1);
}

void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name)
{
	(void)lock; (void)rank; (void)name;
}
unsigned long spin_lock_irqsave(struct spinlock *lock) { (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled)
{
	(void)lock; (void)enabled;
}

int cache_memory_reserve(enum cache_memory_kind kind, size_t bytes, int optional)
{
	(void)kind; (void)bytes; (void)optional;
	return 0;
}
void cache_memory_commit(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void cache_memory_cancel(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void cache_memory_release(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void io_stats_record(enum io_stat_event event, uint64_t bytes) { (void)event; (void)bytes; }

size_t kern_page_size(int level) { (void)level; return PAGE; }
void *kern_pmem_to_kernel(kern_physaddr_t address) { (void)address; return NULL; }

int kern_pmem_alloc_limited(size_t size, size_t alignment, uint64_t max_address,
    size_t boundary, struct kern_pmem *run)
{
	(void)alignment; (void)max_address; (void)boundary;
	run->paddr = next_paddr;
	run->size = size;
	next_paddr += size;
	return 0;
}

int kern_pmem_free(struct kern_pmem *run)
{
	(void)run;
	free_calls++;
	if (free_failures > 0) {
		free_failures--;
		return EBUSY;
	}
	return 0;
}

int kern_pmem_map_uncached(const struct kern_pmem *run, void **mapped)
{
	unsigned index;

	(void)run;
	for (index = 0U; index < WINDOW_SLOTS; index++) {
		if (!slot_mapped[index]) {
			slot_mapped[index] = 1;
			*mapped = (void *)(WINDOW_BASE + (uintptr_t)index * PAGE);
			return 0;
		}
	}
	return ENOMEM;
}

int kern_pmem_unmap_uncached(void *mapped, size_t size)
{
	unsigned index;

	(void)size;
	index = (unsigned)(((uintptr_t)mapped - WINDOW_BASE) / PAGE);
	unmap_calls[index]++;
	if (unmap_refused > 0U) {
		unmap_refused--;
		return EBUSY;
	}
	if (!slot_mapped[index])
		return EINVAL;
	slot_mapped[index] = 0;
	return 0;
}

static struct drv_dma_device *
make_device(int coherent)
{
	struct drv_dma_constraints constraints;
	struct drv_dma_device *device;

	memset(&constraints, 0, sizeof(constraints));
	constraints.address_bits = 32U;
	constraints.max_segment_size = 0x10000U;
	constraints.coherent = coherent;
	if (drv_dma_device_create(&constraints, &device) != 0) {
		printf("FAIL device create\n");
		exit(1);
	}
	return device;
}

/* Unmap succeeds, the physical free fails, and the retry must not unmap again. */
static void
test_retry_after_failed_free(void)
{
	struct drv_dma_device *device = make_device(0);
	struct drv_dma_buffer first, second;

	memset(slot_mapped, 0, sizeof(slot_mapped));
	memset(unmap_calls, 0, sizeof(unmap_calls));
	CHECK(drv_dma_alloc_coherent(device, PAGE, PAGE, &first) == 0);
	CHECK((uintptr_t)first.address == WINDOW_BASE);

	/* The view goes, then the physical release is refused. */
	free_failures = 1;
	drv_dma_free_coherent(device, &first);
	CHECK(unmap_calls[0] == 1U);
	CHECK(first.private_data[0] != 0);

	/* The window gives the same address to a second allocation. */
	CHECK(drv_dma_alloc_coherent(device, PAGE, PAGE, &second) == 0);
	CHECK((uintptr_t)second.address == WINDOW_BASE);
	CHECK(slot_mapped[0] == 1);

	/* The retry returns the memory and leaves the second view alone. */
	drv_dma_free_coherent(device, &first);
	CHECK(first.private_data[0] == 0);
	CHECK(unmap_calls[0] == 1U);
	CHECK(slot_mapped[0] == 1);

	/* The second allocation still unmaps its own view once. */
	drv_dma_free_coherent(device, &second);
	CHECK(unmap_calls[0] == 2U);
	CHECK(slot_mapped[0] == 0);
	CHECK(drv_dma_device_destroy(device) == 0);
}

/* A refused unmap keeps the view, so the retry unmaps it. */
static void
test_retry_after_refused_unmap(void)
{
	struct drv_dma_device *device = make_device(0);
	struct drv_dma_buffer buffer;

	memset(slot_mapped, 0, sizeof(slot_mapped));
	memset(unmap_calls, 0, sizeof(unmap_calls));
	CHECK(drv_dma_alloc_coherent(device, PAGE, PAGE, &buffer) == 0);

	unmap_refused = 1U;
	drv_dma_free_coherent(device, &buffer);
	CHECK(unmap_calls[0] == 1U);
	CHECK(slot_mapped[0] == 1);
	CHECK(buffer.private_data[0] != 0);

	drv_dma_free_coherent(device, &buffer);
	CHECK(unmap_calls[0] == 2U);
	CHECK(slot_mapped[0] == 0);
	CHECK(buffer.private_data[0] == 0);
	CHECK(drv_dma_device_destroy(device) == 0);
}

/* A free that fails twice after the unmap still unmaps once. */
static void
test_repeated_failed_free(void)
{
	struct drv_dma_device *device = make_device(0);
	struct drv_dma_buffer buffer;

	memset(slot_mapped, 0, sizeof(slot_mapped));
	memset(unmap_calls, 0, sizeof(unmap_calls));
	CHECK(drv_dma_alloc_coherent(device, PAGE, PAGE, &buffer) == 0);

	free_failures = 2;
	drv_dma_free_coherent(device, &buffer);
	drv_dma_free_coherent(device, &buffer);
	CHECK(buffer.private_data[0] != 0);
	drv_dma_free_coherent(device, &buffer);
	CHECK(buffer.private_data[0] == 0);
	CHECK(unmap_calls[0] == 1U);
	CHECK(drv_dma_device_destroy(device) == 0);
}

int
main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	test_retry_after_failed_free();
	test_retry_after_refused_unmap();
	test_repeated_failed_free();
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
