/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what RLIMIT_DATA counts (src/kern/vm/vm-data-limit.c): which regions
 * add to the private bytes of a process, and when a request for more stays
 * within a limit, including at the edges of 64 bits.
 *
 * The expected values come from the rule: private committed memory counts,
 * the main stack and shared mappings do not, and a sum is compared by the
 * room left so that it cannot overflow.
 *
 * Build and run from the top of the tree:
 *   B=build/bug723; mkdir -p $B
 *   cc -std=c99 -O1 -g -Wall -Wextra -Werror -Iinclude \
 *      src/kern/vm/vm-data-limit.c tests/vm-data-limit-host-test.c -o $B/vm-data-limit && $B/vm-data-limit
 */

#include <stdint.h>
#include <stdio.h>

#include <kern/vmspace.h>

/* How many checks failed. */
static int failures;

/* Reports one failed check with the line it is at. */
#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL line %d: %s\n", __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

int
main(void)
{
	/* A region with no commit charge counts nothing, whatever it is. */
	CHECK(vm_region_data_charge(0, 0) == 0);
	CHECK(vm_region_data_charge(VM_REGION_BRK, 0) == 0);

	/* Private memory counts what it committed: anonymous, break, file copy-on-write, JIT. */
	CHECK(vm_region_data_charge(0, 4096) == 4096);
	CHECK(vm_region_data_charge(VM_REGION_BRK | VM_REGION_IMMUTABLE, 65536) == 65536);
	CHECK(vm_region_data_charge(VM_REGION_PRIVATE_OBJECT, 8192) == 8192);
	CHECK(vm_region_data_charge(VM_REGION_JIT, 12288) == 12288);

	/* The main stack, a shared mapping, and an attached segment count nothing. */
	CHECK(vm_region_data_charge(VM_REGION_STACK, 1 << 20) == 0);
	CHECK(vm_region_data_charge(VM_REGION_SHARED, 4096) == 0);
	CHECK(vm_region_data_charge(VM_REGION_SYSV_SHM, 4096) == 0);
	CHECK(vm_region_data_charge(VM_REGION_SHARED | VM_REGION_SYSV_SHM, 4096) == 0);

	/* A size wider than 32 bits is kept whole. */
	CHECK(vm_region_data_charge(0, (size_t)1 << 31) == ((uint64_t)1 << 31));

	/* Room: within, at the edge, and one past. */
	CHECK(vm_data_limit_allows(0, 100, 100) == 1);
	CHECK(vm_data_limit_allows(40, 60, 100) == 1);
	CHECK(vm_data_limit_allows(40, 61, 100) == 0);
	CHECK(vm_data_limit_allows(100, 1, 100) == 0);

	/* Adding nothing is allowed even when the limit is below what is counted. */
	CHECK(vm_data_limit_allows(500, 0, 100) == 1);
	CHECK(vm_data_limit_allows(0, 0, 0) == 1);

	/* A limit below what is counted allows no growth. */
	CHECK(vm_data_limit_allows(500, 1, 100) == 0);

	/* A limit of zero allows nothing. */
	CHECK(vm_data_limit_allows(0, 1, 0) == 0);

	/* The sum is not computed, so it cannot wrap around. */
	CHECK(vm_data_limit_allows(UINT64_MAX - 10U, 20U, UINT64_MAX) == 0);
	CHECK(vm_data_limit_allows(UINT64_MAX - 10U, 10U, UINT64_MAX) == 1);
	CHECK(vm_data_limit_allows(10U, UINT64_MAX, UINT64_MAX) == 0);
	CHECK(vm_data_limit_allows(0, UINT64_MAX, UINT64_MAX) == 1);
	CHECK(vm_data_limit_allows(1, UINT64_MAX - 1U, UINT64_MAX) == 1);

	/* Reports the outcome. */
	if (failures != 0) {
		printf("vm-data-limit-host-test: %d checks failed\n", failures);
		return 1;
	}
	printf("vm-data-limit-host-test: all passed\n");
	return 0;
}
