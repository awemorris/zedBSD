/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's sizing of the main stack of a new image on the host
 * (BUG-816).
 *
 * The size is the soft RLIMIT_STACK rounded up to a page, held within
 * EXEC_STACK_MIN and EXEC_STACK_RESERVE_MAX, then cut to what the address
 * space limit leaves after the guard page.  Every expected value below is
 * written from that rule and from the numbers in the bug (8 MiB default,
 * 64 MiB most), not taken from the output of the function.
 *
 * Build and run from the top of the tree (LP64 user):
 *   cc -std=c99 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror \
 *      -DKERN_USER_ABI_LP64 -Iinclude src/kern/exec-stack.c \
 *      tests/exec-stack-host-test.c -o build/tmp/exec-stack-host-test
 *   build/tmp/exec-stack-host-test
 *
 * The last line is "exec-stack-host-test: PASS".
 */

#include <kern/exec-stack.h>
#include <uapi/errno.h>

#include <stdio.h>

/* The numbers of the rule, written out so a change of a constant shows. */
#define KIB 1024ULL
#define MIB (1024ULL * 1024ULL)
#define INFINITE UINT64_MAX
#define PAGE 4096ULL

/* A budget that never limits the stack. */
#define ROOMY (1ULL << 40)

/* The checks run and failed. */
static unsigned checks;
static unsigned failures;

/* One table row: the inputs and the size or error expected. */
struct row {
	const char *name;
	uint64_t soft;
	uint64_t budget;
	int error;
	uint64_t size;
};

/* The table of the cases: defaults, clamps and the address space cut. */
static const struct row rows[] = {
	{"default 8 MiB", 8 * MIB, ROOMY, 0, 8 * MIB},
	{"1 MiB soft is kept (no raise to 8 MiB)", 1 * MIB, ROOMY, 0, 1 * MIB},
	{"infinite soft takes the most", INFINITE, ROOMY, 0, 64 * MIB},
	{"over the most is cut", 128 * MIB, ROOMY, 0, 64 * MIB},
	{"just over the most is cut", 64 * MIB + PAGE, ROOMY, 0, 64 * MIB},
	{"exactly the most", 64 * MIB, ROOMY, 0, 64 * MIB},
	{"64 KiB soft is raised to the least", 64 * KIB, ROOMY, 0, 128 * KIB},
	{"zero soft is raised to the least", 0, ROOMY, 0, 128 * KIB},
	{"exactly the least", 128 * KIB, ROOMY, 0, 128 * KIB},
	{"odd soft rounds up to a page", 128 * KIB + 1, ROOMY, 0, 128 * KIB + PAGE},
	{"odd 8 MiB rounds up", 8 * MIB - 1, ROOMY, 0, 8 * MIB},
	{"infinite soft cut to a 32 MiB budget", INFINITE, 32 * MIB, 0, 32 * MIB - PAGE},
	{"8 MiB soft, 64 MiB budget, fits", 8 * MIB, 64 * MIB, 0, 8 * MIB},
	{"8 MiB soft cut to a 4 MiB budget", 8 * MIB, 4 * MIB, 0, 4 * MIB - PAGE},
	{"budget of the least plus the guard fits", 8 * MIB, 128 * KIB + PAGE, 0, 128 * KIB},
	{"budget one page short of the least", 8 * MIB, 128 * KIB, ENOMEM, 0},
	{"budget of only the guard", 8 * MIB, PAGE, ENOMEM, 0},
	{"budget of nothing", 8 * MIB, 0, ENOMEM, 0},
	{"budget less than a page past the guard", 8 * MIB, 128 * KIB + PAGE + 1, 0, 128 * KIB},
};

/* Counts one check and prints a failure. */
static void
check(int ok, const char *name, const char *what)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL %s: %s\n", name, what);
	}
}

/* Runs one table row. */
static void
run_row(const struct row *row)
{
	size_t size;
	int error;

	size = 0xdeadU;
	error = exec_stack_reserve_size(row->soft, row->budget, &size);
	check(error == row->error, row->name, "error");
	if (row->error == 0) {
		check(size == row->size, row->name, "size");
		check((size & (PAGE - 1U)) == 0, row->name, "page multiple");
		check(size >= EXEC_STACK_MIN, row->name, "at least the least");
		check(size <= EXEC_STACK_RESERVE_MAX, row->name, "at most the most");
		check(size + EXEC_STACK_GUARD_SIZE <= row->budget, row->name, "inside the budget");
	} else {
		check(size == 0xdeadU, row->name, "size untouched on failure");
	}
}

int
main(void)
{
	size_t count;
	size_t index;
	size_t size;

	count = sizeof(rows) / sizeof(rows[0]);
	for (index = 0; index < count; index++)
		run_row(&rows[index]);

	/* The constants are the numbers of the design. */
	check(EXEC_STACK_DEFAULT_SIZE == 8 * MIB, "constants", "default is 8 MiB");
	check(EXEC_STACK_MIN == 128 * KIB, "constants", "least is 128 KiB");
	check(EXEC_STACK_RESERVE_MAX == 64 * MIB, "constants", "most is 64 MiB");
	check(EXEC_STACK_GUARD_SIZE == PAGE, "constants", "guard is a page");

	/* The default soft limit is the size a fresh process gets. */
	size = 0;
	check(exec_stack_reserve_size(EXEC_STACK_DEFAULT_SIZE, ROOMY, &size) == 0 &&
	    size == 8 * MIB, "default", "a fresh process gets 8 MiB");

	/* A missing result is refused. */
	check(exec_stack_reserve_size(8 * MIB, ROOMY, NULL) == EINVAL, "null", "EINVAL");

	printf("%u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("exec-stack-host-test: FAIL\n");
		return 1;
	}
	printf("exec-stack-host-test: PASS\n");

	return 0;
}
