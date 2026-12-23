/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs vmspace_region_protection() on the host.
 *
 * The kernel source src/kern/vm/vmspace-map.c is linked in as it is built.
 * The locks and the lookup of the region are replaced here: the region is
 * there only while both locks are held, and once either is released another
 * thread has freed it, so its memory holds something else.
 *
 * It checks that both protections are those the region had under the locks,
 * that a range no region contains and the kernel's own space are refused, and
 * that the locks are given back each time.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -Iinclude -Iinclude/libc \
 *      -Isrc -no-pie -Wl,--unresolved-symbols=ignore-all \
 *      tests/vmspace-region-protection-host-test.c \
 *      src/kern/vm/vmspace-map.c \
 *      -o build/tmp/vmspace-region-protection-host-test
 *   build/tmp/vmspace-region-protection-host-test
 *
 * The last line is "vmspace-region-protection-host-test: PASS".
 */

#include "../src/kern/vm/vmspace-internal.h"
#include <hal/hal.h>
#include <kern/kcrt.h>
#include <uapi/errno.h>

int printf(const char *, ...);
void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The space, its one region, and which of the two locks are held. */
#define REGION_BASE 0x10000U
#define REGION_SIZE 0x2000U
#define REGION_PROT (HAL_SPACE_READ | HAL_SPACE_EXEC)
#define REGION_MAX_PROT (HAL_SPACE_READ | HAL_SPACE_WRITE | HAL_SPACE_EXEC)

static struct vmspace space;
static struct vm_region region;
static int metadata_held;
static int space_held;

struct vmspace kernel_vmspace;

/* Another thread frees the region as soon as it may. */
static void
region_freed(void)
{
	kern_memset(&region, 0xa5, sizeof(region));
}

void
vm_metadata_enter(void)
{
	CHECK(!metadata_held && !space_held);
	metadata_held = 1;
}

void
vm_metadata_leave(void)
{
	CHECK(metadata_held && !space_held);
	metadata_held = 0;
	region_freed();
}

void
rwlock_wlock(struct rwlock *lock)
{
	CHECK(lock == &space.lock && metadata_held && !space_held);
	space_held = 1;
}

void
rwlock_wunlock(struct rwlock *lock)
{
	CHECK(lock == &space.lock && space_held);
	space_held = 0;
	region_freed();
}

struct vm_region *
vmspace_find_region_locked(struct vmspace *vm, uintptr_t address, size_t size)
{
	CHECK(vm == &space && metadata_held && space_held);
	if (address < REGION_BASE ||
	    address + size > REGION_BASE + REGION_SIZE)
		return NULL;
	return &region;
}

/* Asks about a range of a space whose region is there again. */
static int
ask(struct vmspace *vm, uintptr_t address, uint32_t *prot, uint32_t *max_prot)
{
	int error;

	kern_memset(&region, 0, sizeof(region));
	region.start = REGION_BASE;
	region.size = REGION_SIZE;
	region.prot = REGION_PROT;
	region.max_prot = REGION_MAX_PROT;
	*prot = 0;
	*max_prot = 0;
	error = vmspace_region_protection(vm, address, 16, prot, max_prot);
	CHECK(!metadata_held && !space_held);
	return error;
}

int
main(void)
{
	uint32_t prot;
	uint32_t max_prot;

	/* What is reported is what the region had, though it is gone by now. */
	CHECK(ask(&space, REGION_BASE + 8, &prot, &max_prot) == 0);
	CHECK(prot == REGION_PROT && max_prot == REGION_MAX_PROT);

	/* Nothing is reported where no region contains the range. */
	CHECK(ask(&space, REGION_BASE + REGION_SIZE - 8, &prot, &max_prot) == EFAULT);
	CHECK(prot == 0 && max_prot == 0);
	CHECK(ask(&kernel_vmspace, REGION_BASE, &prot, &max_prot) == EFAULT);
	CHECK(ask(NULL, REGION_BASE, &prot, &max_prot) == EFAULT);
	printf("vmspace-region-protection-host-test: PASS\n");
	return 0;
}
