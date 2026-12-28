/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the lines of the batched journal's operation gate in
 * src/kern/fs/ufs-j3-gate.h: the lines of each kind's budget on aligned
 * and unaligned partitions of 8 KiB, 32 KiB and 4 KiB blocks, the size of
 * the reserve, and the decisions a begin makes about them.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Isrc/kern/fs \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/ufs-j3-gate-host-test.c -o <out> && <out>
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ufs-j3-gate.h"

static int failures;
static int checks;

static void
expect(
	const char *what,
	uint64_t got,
	uint64_t want)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL %s: got %llu, want %llu\n", what, (unsigned long long)got, (unsigned long long)want);
	}
}

/* A journal with plenty of room in every dimension but lines, which follow the volume. */
static void
shape(
	struct ufs_j3_geometry *geometry,
	uint32_t block_bytes,
	int aligned)
{
	memset(geometry, 0, sizeof(*geometry));
	geometry->block_sectors = block_bytes / 512U;
	geometry->payload_max = 100000U;
	geometry->ranges_max = 4096U;
	geometry->freed_capacity = 8192U;
	j3_gate_lines_shape(geometry, block_bytes, 4096U, aligned);
}

static uint32_t
kind_lines(
	const struct ufs_j3_geometry *geometry,
	enum ufs_j3_op_kind kind)
{
	struct ufs_j3_budget budget;

	j3_gate_budget(geometry, kind, &budget);
	return budget.lines;
}

/* The decision for a begin, with the amounts given in lines and the other dimensions as named. */
static enum ufs_j3_admit
decide(
	const struct ufs_j3_geometry *geometry,
	uint32_t used_lines,
	uint32_t used_sectors,
	uint32_t used_freed,
	uint32_t reserved_lines,
	uint32_t ahead_lines,
	uint32_t budget_lines,
	unsigned ops)
{
	struct ufs_j3_budget used;
	struct ufs_j3_budget reserved;
	struct ufs_j3_budget ahead;
	struct ufs_j3_budget budget;

	memset(&used, 0, sizeof(used));
	memset(&reserved, 0, sizeof(reserved));
	memset(&ahead, 0, sizeof(ahead));
	memset(&budget, 0, sizeof(budget));
	used.lines = used_lines;
	used.sectors = used_sectors;
	used.freed = used_freed;
	reserved.lines = reserved_lines;
	ahead.lines = ahead_lines;
	budget.lines = budget_lines;
	budget.sectors = 16U;
	return j3_gate_decide(geometry, &used, &reserved, &ahead, &budget, ops);
}

int
main(void)
{
	struct ufs_j3_geometry plain;
	struct ufs_j3_geometry other;
	struct ufs_j3_budget floor;
	struct ufs_j3_budget limit;
	struct ufs_j3_budget left;
	struct ufs_j3_budget budget;

	/* 8 KiB blocks on a partition that starts on a line: 2 lines a block, 2 for the summaries. */
	shape(&plain, 8192U, 1);
	expect("8K block lines", plain.block_lines, 2);
	expect("8K super lines", plain.super_lines, 2);
	expect("8K reserve", plain.lines_max, 216);
	expect("8K INODE", kind_lines(&plain, J3_OP_INODE), 6);
	expect("8K RECLAIM", kind_lines(&plain, J3_OP_RECLAIM), 16);
	j3_gate_trunc_floor(&plain, &floor);
	expect("8K TRUNC floor", floor.lines, 20);
	expect("8K TRUNC", kind_lines(&plain, J3_OP_TRUNC), 20);
	expect("8K ALLOC", kind_lines(&plain, J3_OP_ALLOC), 22);
	expect("8K XATTR", kind_lines(&plain, J3_OP_XATTR), 22);
	expect("8K QUOTA", kind_lines(&plain, J3_OP_QUOTA), 26);
	expect("8K NAME", kind_lines(&plain, J3_OP_NAME), 34);
	expect("8K RENAME", kind_lines(&plain, J3_OP_RENAME), 36);

	/* Off a line: one more line each, the reserve as before. */
	shape(&other, 8192U, 0);
	expect("8K off, block lines", other.block_lines, 3);
	expect("8K off, super lines", other.super_lines, 3);
	expect("8K off, reserve", other.lines_max, 216);
	expect("8K off, INODE", kind_lines(&other, J3_OP_INODE), 9);
	expect("8K off, NAME", kind_lines(&other, J3_OP_NAME), 51);
	expect("8K off, RENAME", kind_lines(&other, J3_OP_RENAME), 54);
	expect("8K off, fits", (uint64_t)j3_gate_fits(&other), 1);

	/* 32 KiB blocks (4 KiB sectors), aligned and off. */
	shape(&other, 32768U, 1);
	expect("32K reserve", other.lines_max, 828);
	expect("32K RENAME", kind_lines(&other, J3_OP_RENAME), 138);
	shape(&other, 32768U, 0);
	expect("32K off, reserve", other.lines_max, 828);
	expect("32K off, RENAME", kind_lines(&other, J3_OP_RENAME), 156);

	/* 4 KiB blocks, aligned and off. */
	shape(&other, 4096U, 1);
	expect("4K reserve", other.lines_max, 114);
	expect("4K RENAME", kind_lines(&other, J3_OP_RENAME), 19);
	shape(&other, 4096U, 0);
	expect("4K off, reserve", other.lines_max, 114);
	expect("4K off, RENAME", kind_lines(&other, J3_OP_RENAME), 37);

	/* The limits: all the reserve, no spare. */
	j3_gate_admit_limit(&plain, &limit);
	expect("admit limit", limit.lines, 216);
	j3_gate_physical_limit(&plain, &limit);
	expect("physical limit", limit.lines, 216);

	/* Twice the largest has to fit in the reserve. */
	expect("8K fits", (uint64_t)j3_gate_fits(&plain), 1);
	other = plain;
	other.lines_max = 72U;
	expect("twice a rename fits", (uint64_t)j3_gate_fits(&other), 1);
	other.lines_max = 71U;
	expect("less than twice a rename does not", (uint64_t)j3_gate_fits(&other), 0);

	/* Nothing in flight, the transaction empty: admitted up to the reserve, then waits for lines. */
	expect("empty, nothing away", decide(&plain, 0, 0, 0, 0, 0, 36, 0), J3_ADMIT);
	expect("empty, the rest taken exactly", decide(&plain, 180, 0, 0, 0, 0, 36, 0), J3_ADMIT);
	expect("empty, one line short", decide(&plain, 181, 0, 0, 0, 0, 36, 0), J3_ADMIT_RETURN);
	expect("empty, a neighbour's two lines, off a line", decide(&plain, 2, 0, 0, 0, 0, 54, 0), J3_ADMIT);

	/* The empty rule takes any other room, never lines. */
	memset(&budget, 0, sizeof(budget));
	budget.sectors = 200000U;
	budget.lines = 36U;
	memset(&left, 0, sizeof(left));
	expect("empty, too many sectors", j3_gate_decide(&plain, &left, &left, &left, &budget, 0), J3_ADMIT_EMPTY);
	left.lines = 200U;
	{
		struct ufs_j3_budget none;

		memset(&none, 0, sizeof(none));
		expect("empty, too many sectors and lines away",
		       j3_gate_decide(&plain, &left, &none, &none, &budget, 0), J3_ADMIT_RETURN);
	}

	/* Lines away and a transaction that holds something: a commit. */
	expect("not empty, lines away", decide(&plain, 200, 0, 1, 0, 0, 36, 0), J3_ADMIT_CLOSE);
	expect("not empty, sectors full", decide(&plain, 0, 99999U, 0, 0, 0, 36, 0), J3_ADMIT_CLOSE);

	/* Operations in flight: wait while their return makes room, else commit. */
	expect("reserved fill the reserve", decide(&plain, 0, 0, 0, 200, 0, 36, 5), J3_ADMIT_WAIT);
	expect("away lines past the reserve", decide(&plain, 200, 0, 0, 0, 0, 36, 1), J3_ADMIT_CLOSE);

	/* The waiter ahead holds its lines back. */
	expect("beside the head's budget", decide(&plain, 100, 0, 0, 44, 36, 36, 1), J3_ADMIT);
	expect("the head's budget held back", decide(&plain, 100, 0, 0, 44, 37, 36, 1), J3_ADMIT_WAIT);

	/* A truncate step's next block is asked in the room that is left, not in lines. */
	memset(&left, 0, sizeof(left));
	left.sectors = 100000U;
	left.ranges = 4096U;
	left.freed = 8192U;
	expect("truncate takes its next block", (uint64_t)j3_gate_trunc_next_fits(&plain, &left, 1, 2, 1), 1);

	printf("ufs-j3-gate-host-test: %d checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("ufs-j3-gate-host-test: FAIL\n");
		return 1;
	}
	printf("ufs-j3-gate-host-test: PASS\n");
	return 0;
}
