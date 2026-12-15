/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/percpu-index.h: which per-CPU record an address
 * starts.
 *
 * The expected values follow from the rule in the header: an address names
 * record n when it is base plus n times the size with n below the count,
 * and names none (the unknown value) otherwise: below the table, at or past
 * its end, inside a record, or wrapped around the top of the address space.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/hal-percpu-index-host-test.c -o build/hal-percpu-index-host-test && \
 *     ./build/hal-percpu-index-host-test
 *
 * The last line is "PASS" or "FAIL".
 */

#include <stdint.h>
#include <stdio.h>

#include "../src/hal/percpu-index.h"

/* The value of an address that starts no record. */
#define U HAL_FATAL_GUARD_CPU_UNKNOWN

/* Table A: four records of 0x40 bytes from 0x1000. */
#define A_BASE	0x1000UL
#define A_COUNT	4U
#define A_SIZE	0x40UL

/* How many checks failed. */
static unsigned failures;

/*
 * Checks one lookup against the expected value.
 */
static void
check(
	const char *name,
	uintptr_t base,
	unsigned count,
	size_t size,
	uintptr_t value,
	unsigned expected)
{
	unsigned got;

	/* Looks the address up. */
	got = hal_percpu_index_of(base, count, size, value);

	/* Reports a mismatch with both values. */
	if (got != expected) {
		printf("FAIL %s: value %#lx gave %u, expected %u\n",
		       name, (unsigned long)value, got, expected);
		failures++;
	}
}

int
main(void)
{
	/* P1: the start of each record of table A. */
	check("P1a", A_BASE, A_COUNT, A_SIZE, 0x1000UL, 0U);
	check("P1b", A_BASE, A_COUNT, A_SIZE, 0x1040UL, 1U);
	check("P1c", A_BASE, A_COUNT, A_SIZE, 0x10c0UL, 3U);

	/* P2: the end of table A, the first address past the last record. */
	check("P2a", A_BASE, A_COUNT, A_SIZE, 0x1100UL, U);
	check("P2b", A_BASE, A_COUNT, A_SIZE, 0x1140UL, U);

	/* P3: below table A, including a multiple of the size below the base. */
	check("P3a", A_BASE, A_COUNT, A_SIZE, 0xfffUL, U);
	check("P3b", A_BASE, A_COUNT, A_SIZE, 0UL, U);
	check("P3c", A_BASE, A_COUNT, A_SIZE, 0xfc0UL, U);

	/* P4: inside a record of table A. */
	check("P4a", A_BASE, A_COUNT, A_SIZE, 0x1001UL, U);
	check("P4b", A_BASE, A_COUNT, A_SIZE, 0x103fUL, U);
	check("P4c", A_BASE, A_COUNT, A_SIZE, 0x1080UL + 8UL, U);

	/* P5: the largest values. */
	check("P5a", A_BASE, A_COUNT, A_SIZE, UINTPTR_MAX, U);
	check("P5b", A_BASE, A_COUNT, A_SIZE, UINTPTR_MAX - 0x3fUL, U);

	/* P6: a table at the top of the address space; zero is the wrapped value. */
	check("P6a", UINTPTR_MAX - 0xffUL, 2U, 0x80UL, UINTPTR_MAX - 0xffUL, 0U);
	check("P6b", UINTPTR_MAX - 0xffUL, 2U, 0x80UL, UINTPTR_MAX - 0xffUL + 0x80UL, 1U);
	check("P6c", UINTPTR_MAX - 0xffUL, 2U, 0x80UL, 0UL, U);

	/* P7: a record size that is not a power of two. */
	check("P7a", 0x2000UL, 3U, 0x58UL, 0x2000UL + 0x58UL * 2UL, 2U);
	check("P7b", 0x2000UL, 3U, 0x58UL, 0x2000UL + 0x58UL * 3UL, U);
	check("P7c", 0x2000UL, 3U, 0x58UL, 0x2000UL + 0x58UL + 8UL, U);

	/* P8: an empty table names nothing. */
	check("P8", 0x1000UL, 0U, 0x40UL, 0x1000UL, U);

	/* Reports the result on the last line. */
	if (failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
