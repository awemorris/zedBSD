/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the C library's heap on a machine with real memory: a block that is
 * doubled past the 4 GiB the break could hold, small blocks past the break,
 * the commit given back, the commit running out, and RLIMIT_DATA.
 *
 * Usage: libc-heap-hw-test CASE [ARGUMENT]
 *   h1 [GIB]    doubles one block from 64 KiB to GIB GiB (default 8), checking
 *               the first and the last bytes of what it had before
 *   h2 [GIB]    takes 16 KiB blocks until GIB GiB (default 6) are held, checks
 *               each, and frees them all
 *   h3          takes and frees 2 GiB and compares the commit before and after
 *   h4          takes 1 GiB blocks until the system refuses, then frees them
 *               and compares the commit; run it alone, it uses all commit
 *   h5          under `ulimit -d 1048576` (1 GiB): 2 GiB is refused, small
 *               blocks stop near 1 GiB, a no-access mapping of 4 GiB is made
 *               and refused when it is opened
 *
 * Each case prints one line `CASE: PASS` or `CASE: FAIL (why)` and exits 0
 * only for PASS.  The commit is read from `sysctl vm.commit` (used=BYTES);
 * a system without it skips the commit checks and says so.
 *
 * The program has no zedBSD-specific call, so the logic can be tried on any
 * POSIX host with small sizes: h1 and h2 take a number with the suffix m for
 * MiB (h1 512m, h2 256m).
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>

#define KIB ((size_t)1 << 10)
#define MIB ((size_t)1 << 20)
#define GIB ((size_t)1 << 30)

static int commit_available;

static int read_commit(unsigned long long *used);
static size_t parse_size(const char *text, size_t default_gib);
static int fail(const char *name, const char *why);
static unsigned char pattern(size_t offset);
static int case_h1(const char *argument);
static int case_h2(const char *argument);
static int case_h3(void);
static int case_h4(void);
static int case_h5(void);

int
main(int argc, char **argv)
{
	const char *argument;
	unsigned long long used;

	/* Needs a case name. */
	if (argc < 2) {
		printf("usage: libc-heap-hw-test h1|h2|h3|h4|h5 [ARGUMENT]\n");
		return 2;
	}
	argument = NULL;
	if (argc > 2)
		argument = argv[2];

	/* Finds out whether the commit can be read. */
	commit_available = read_commit(&used);
	if (!commit_available)
		printf("note: sysctl vm.commit is not available, commit checks are skipped\n");

	/* Runs the case. */
	if (strcmp(argv[1], "h1") == 0)
		return case_h1(argument);
	if (strcmp(argv[1], "h2") == 0)
		return case_h2(argument);
	if (strcmp(argv[1], "h3") == 0)
		return case_h3();
	if (strcmp(argv[1], "h4") == 0)
		return case_h4();
	if (strcmp(argv[1], "h5") == 0)
		return case_h5();
	printf("unknown case %s\n", argv[1]);
	return 2;
}

/* Reads the commit in use, in bytes, from `sysctl vm.commit`.  Returns 1 when it could. */
static int
read_commit(
	unsigned long long *used)
{
	FILE *pipe;
	char line[512];
	char *found;
	int ok;

	/* Runs the command and finds `used=` in its line. */
	ok = 0;
	pipe = popen("sysctl vm.commit 2>/dev/null", "r");
	if (pipe == NULL)
		return 0;
	if (fgets(line, sizeof(line), pipe) != NULL) {
		found = strstr(line, "used=");
		if (found != NULL && sscanf(found, "used=%llu", used) == 1)
			ok = 1;
	}
	(void)pclose(pipe);
	return ok;
}

/* Parses a size: GiB by default, or MiB with the suffix m. */
static size_t
parse_size(
	const char *text,
	size_t default_gib)
{
	char *end;
	unsigned long value;

	/* No argument: the default. */
	if (text == NULL)
		return default_gib * GIB;

	/* A number, and its unit. */
	value = strtoul(text, &end, 10);
	if (*end == 'm')
		return (size_t)value * MIB;
	return (size_t)value * GIB;
}

/* Prints a failure and returns the exit code. */
static int
fail(
	const char *name,
	const char *why)
{
	printf("%s: FAIL (%s, errno %d)\n", name, why, errno);
	return 1;
}

/* The byte a pattern holds at an offset. */
static unsigned char
pattern(
	size_t offset)
{
	return (unsigned char)(offset * 131U + (offset >> 13) * 7U + 3U);
}

/* Doubles one block, checking what it had. */
static int
case_h1(
	const char *argument)
{
	unsigned char *block;
	unsigned char *grown;
	size_t limit;
	size_t size;
	size_t old_size;
	size_t offset;
	size_t step;

	/* Starts with 64 KiB filled with the pattern. */
	limit = parse_size(argument, 8);
	size = 64 * KIB;
	block = malloc(size);
	if (block == NULL)
		return fail("h1", "first malloc");
	for (offset = 0; offset < size; offset++)
		block[offset] = pattern(offset);

	/* Doubles to the limit: the old contents must survive, and the new part is filled. */
	while (size < limit) {
		old_size = size;
		size *= 2;
		errno = 0;
		grown = realloc(block, size);
		if (grown == NULL) {
			printf("h1: stopped at %zu MiB\n", size / MIB);
			return fail("h1", "realloc");
		}
		block = grown;

		/* The old part, sampled every 4 KiB and at its ends. */
		for (offset = 0; offset < old_size; offset += 4096U) {
			if (block[offset] != pattern(offset))
				return fail("h1", "old contents changed");
		}
		if (block[old_size - 1U] != pattern(old_size - 1U))
			return fail("h1", "old last byte changed");

		/* The new part, written a byte per page and at its end. */
		for (step = old_size; step < size; step += 4096U)
			block[step] = pattern(step);
		block[size - 1U] = pattern(size - 1U);
		printf("h1: %zu MiB ok\n", size / MIB);
	}
	free(block);
	printf("h1: PASS\n");
	return 0;
}

/* Takes 16 KiB blocks past the break and frees them. */
static int
case_h2(
	const char *argument)
{
	unsigned char **blocks;
	size_t total;
	size_t count;
	size_t index;
	size_t taken;

	/* A table of the blocks, in memory of its own. */
	total = parse_size(argument, 6);
	count = total / (16 * KIB);
	blocks = mmap(NULL, count * sizeof(blocks[0]), PROT_READ | PROT_WRITE,
		      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (blocks == MAP_FAILED)
		return fail("h2", "table");

	/* Takes and marks each block at both ends. */
	taken = 0;
	for (index = 0; index < count; index++) {
		blocks[index] = malloc(16 * KIB);
		if (blocks[index] == NULL) {
			printf("h2: stopped at %zu MiB\n", taken * 16U / 1024U);
			return fail("h2", "malloc");
		}
		blocks[index][0] = (unsigned char)index;
		blocks[index][16 * KIB - 1U] = (unsigned char)(index >> 8);
		taken++;
	}

	/* Checks the marks, then frees everything. */
	for (index = 0; index < count; index++) {
		if (blocks[index][0] != (unsigned char)index ||
		    blocks[index][16 * KIB - 1U] != (unsigned char)(index >> 8))
			return fail("h2", "a block changed");
	}
	for (index = 0; index < count; index++)
		free(blocks[index]);
	munmap(blocks, count * sizeof(blocks[0]));
	printf("h2: PASS (%zu blocks)\n", count);
	return 0;
}

/* Takes and frees 2 GiB and compares the commit. */
static int
case_h3(void)
{
	unsigned long long before;
	unsigned long long during;
	unsigned long long after;
	unsigned char *block;

	/* The commit before. */
	before = 0;
	after = 0;
	during = 0;
	if (commit_available)
		(void)read_commit(&before);

	/* Takes 2 GiB and touches its ends. */
	block = malloc(2 * GIB);
	if (block == NULL)
		return fail("h3", "malloc 2 GiB");
	block[0] = 1;
	block[2 * GIB - 1U] = 2;
	if (commit_available) {
		(void)read_commit(&during);
		if (during < before + 2ULL * GIB - MIB)
			return fail("h3", "commit did not grow by the block");
	}

	/* Frees it: the commit is what it was, within a mebibyte. */
	free(block);
	if (commit_available) {
		(void)read_commit(&after);
		if (after > before + MIB || after + MIB < before)
			return fail("h3", "commit did not return");
	}
	printf("h3: PASS (before %llu, during %llu, after %llu)\n", before, during, after);
	return 0;
}

/* Takes 1 GiB blocks until the system refuses. */
static int
case_h4(void)
{
	unsigned char **blocks;
	unsigned long long before;
	unsigned long long after;
	size_t capacity;
	size_t count;
	size_t index;
	int refused_errno;

	/* A table of the blocks. */
	capacity = 4096;
	blocks = mmap(NULL, capacity * sizeof(blocks[0]), PROT_READ | PROT_WRITE,
		      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (blocks == MAP_FAILED)
		return fail("h4", "table");
	before = 0;
	after = 0;
	if (commit_available)
		(void)read_commit(&before);

	/* Takes blocks until one is refused. */
	count = 0;
	errno = 0;
	while (count < capacity) {
		blocks[count] = malloc(GIB);
		if (blocks[count] == NULL)
			break;
		blocks[count][0] = 1;
		count++;
	}
	refused_errno = errno;
	printf("h4: %zu GiB taken before the refusal\n", count);
	if (count == capacity)
		return fail("h4", "never refused");
	if (refused_errno != ENOMEM)
		return fail("h4", "the refusal was not ENOMEM");

	/* Frees them: the process is alive and the commit is back. */
	for (index = 0; index < count; index++)
		free(blocks[index]);
	if (commit_available) {
		(void)read_commit(&after);
		if (after > before + MIB || after + MIB < before)
			return fail("h4", "commit did not return");
	}
	printf("h4: PASS (before %llu, after %llu)\n", before, after);
	return 0;
}

/* Runs under a 1 GiB RLIMIT_DATA. */
static int
case_h5(void)
{
	struct rlimit limit;
	unsigned char *block;
	unsigned char *probe;
	unsigned char **blocks;
	size_t count;
	size_t index;
	size_t capacity;
	int error;

	/* The limit is the shell's `ulimit -d 1048576`. */
	error = getrlimit(RLIMIT_DATA, &limit);
	if (error != 0)
		return fail("h5", "getrlimit");
	if (limit.rlim_cur != (rlim_t)GIB) {
		printf("h5: run under `ulimit -d 1048576` (limit is %llu bytes)\n",
		       (unsigned long long)limit.rlim_cur);
		return 2;
	}

	/* A table for the blocks first, so that it is counted before the loop. */
	capacity = 2048;
	blocks = malloc(capacity * sizeof(blocks[0]));
	if (blocks == NULL)
		return fail("h5", "table");

	/* A block above the limit is refused. */
	errno = 0;
	block = malloc(2 * GIB);
	if (block != NULL)
		return fail("h5", "2 GiB was given");
	if (errno != ENOMEM)
		return fail("h5", "2 GiB was refused without ENOMEM");

	/* Small blocks stop below the limit, and not far below it. */
	count = 0;
	while (count < capacity) {
		blocks[count] = malloc(MIB);
		if (blocks[count] == NULL)
			break;
		blocks[count][0] = 1;
		count++;
	}
	printf("h5: %zu MiB taken before the refusal\n", count);
	if (count == capacity)
		return fail("h5", "never refused");
	if (count > 1024U)
		return fail("h5", "more than the limit was given");
	if (count < 900U)
		return fail("h5", "stopped far below the limit");
	for (index = 0; index < count; index++)
		free(blocks[index]);

	/* A mapping with no access is not counted until it is opened. */
	probe = mmap(NULL, 4 * GIB, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (probe == MAP_FAILED)
		return fail("h5", "no-access mapping of 4 GiB");
	errno = 0;
	error = mprotect(probe, 4 * GIB, PROT_READ | PROT_WRITE);
	if (error == 0)
		return fail("h5", "mprotect of 4 GiB succeeded");
	if (errno != ENOMEM)
		return fail("h5", "mprotect was refused without ENOMEM");
	munmap(probe, 4 * GIB);
	printf("h5: PASS\n");
	return 0;
}
