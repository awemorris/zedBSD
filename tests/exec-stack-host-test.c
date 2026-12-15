/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's sizing and limit rules of the main stack of a new image on
 * the host (BUG-816).
 *
 * The depth the soft RLIMIT_STACK allows is the soft limit rounded up to a
 * page, held within EXEC_STACK_MIN and EXEC_STACK_RESERVE_MAX.  The mapping
 * is that depth raised to EXEC_STACK_RESERVE_MIN, then cut to what the address
 * space limit leaves after the guard page.  A fault below the soft depth is
 * refused unless the page was already reached.  Every expected value below is
 * written from those rules and from the numbers in the bug (8 MiB default and
 * least mapping, 64 MiB most), not taken from the output of the functions.
 *
 * Build and run from the top of the tree (LP64 user):
 *   cc -std=c99 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror \
 *      -DKERN_USER_ABI_LP64 -Iinclude src/kern/exec/exec-stack.c \
 *      tests/exec-stack-host-test.c -o build/tmp/exec-stack-host-test
 *   build/tmp/exec-stack-host-test
 *
 * For an ILP32 user (32-bit uintptr_t) add -m32 and drop the ABI define.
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

/* The end of the stack mapping the fault cases use (a page multiple). */
#define TOP ((uintptr_t)0x40000000UL)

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

/* The table of the cases: defaults, the least mapping, clamps and the cut. */
static const struct row rows[] = {
	{"default 8 MiB", 8 * MIB, ROOMY, 0, 8 * MIB},
	{"1 MiB soft is raised to the least mapping", 1 * MIB, ROOMY, 0, 8 * MIB},
	{"infinite soft takes the most", INFINITE, ROOMY, 0, 64 * MIB},
	{"over the most is cut", 100 * MIB, ROOMY, 0, 64 * MIB},
	{"just over the most is cut", 64 * MIB + PAGE, ROOMY, 0, 64 * MIB},
	{"exactly the most", 64 * MIB, ROOMY, 0, 64 * MIB},
	{"64 KiB soft is raised to the least mapping", 64 * KIB, ROOMY, 0, 8 * MIB},
	{"zero soft is raised to the least mapping", 0, ROOMY, 0, 8 * MIB},
	{"exactly the least stack", 128 * KIB, ROOMY, 0, 8 * MIB},
	{"just over 8 MiB rounds up", 8 * MIB + 1, ROOMY, 0, 8 * MIB + PAGE},
	{"odd 8 MiB rounds up", 8 * MIB - 1, ROOMY, 0, 8 * MIB},
	{"infinite soft cut to a 32 MiB budget", INFINITE, 32 * MIB, 0, 32 * MIB - PAGE},
	{"8 MiB soft, 64 MiB budget, fits", 8 * MIB, 64 * MIB, 0, 8 * MIB},
	{"8 MiB soft cut to a 4 MiB budget", 8 * MIB, 4 * MIB, 0, 4 * MIB - PAGE},
	{"1 MiB soft cut to a 4 MiB budget", 1 * MIB, 4 * MIB, 0, 4 * MIB - PAGE},
	{"budget 9 MiB plus a page cuts 10 MiB soft to 9 MiB", 10 * MIB, 9 * MIB + PAGE, 0, 9 * MIB},
	{"budget of the least plus the guard fits", 8 * MIB, 128 * KIB + PAGE, 0, 128 * KIB},
	{"budget one page short of the least", 8 * MIB, 128 * KIB, ENOMEM, 0},
	{"budget of only the guard", 8 * MIB, PAGE, ENOMEM, 0},
	{"budget of nothing", 8 * MIB, 0, ENOMEM, 0},
	{"budget less than a page past the guard", 8 * MIB, 128 * KIB + PAGE + 1, 0, 128 * KIB},
};

/* One row of the soft depth: the soft limit and the depth it allows. */
struct soft_row {
	const char *name;
	uint64_t soft;
	uint64_t depth;
};

/* The table of the soft depth: clamps, rounding and no overflow. */
static const struct soft_row soft_rows[] = {
	{"zero is the least", 0, 128 * KIB},
	{"64 KiB is the least", 64 * KIB, 128 * KIB},
	{"exactly the least", 128 * KIB, 128 * KIB},
	{"just over the least rounds up", 128 * KIB + 1, 128 * KIB + PAGE},
	{"1 MiB is kept", 1 * MIB, 1 * MIB},
	{"just over 8 MiB rounds up", 8 * MIB + 1, 8 * MIB + PAGE},
	{"8 MiB is kept", 8 * MIB, 8 * MIB},
	{"exactly the most", 64 * MIB, 64 * MIB},
	{"just under the most rounds to the most", 64 * MIB - 1, 64 * MIB},
	{"just over the most", 64 * MIB + 1, 64 * MIB},
	{"infinite is the most", INFINITE, 64 * MIB},
	{"one below infinite does not overflow", INFINITE - 1, 64 * MIB},
	{"a value that overflows in rounding", INFINITE - PAGE + 2, 64 * MIB},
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

/* Runs the soft depth rows. */
static void
run_soft_rows(void)
{
	size_t count;
	size_t index;
	uint64_t depth;

	count = sizeof(soft_rows) / sizeof(soft_rows[0]);
	for (index = 0; index < count; index++) {
		depth = exec_stack_soft_size(soft_rows[index].soft);
		check(depth == soft_rows[index].depth, soft_rows[index].name, "depth");
		check((depth & (PAGE - 1U)) == 0, soft_rows[index].name, "page multiple");
	}
}

/*
 * One fault decision: with the stack top at TOP, the reach and the soft limit
 * given, asks about a page and checks the answer and the reach after it.
 */
static void
fault_case(
	const char *name,
	uintptr_t reach,
	uint64_t soft,
	uint64_t depth,
	int allowed,
	uintptr_t reach_after)
{
	uintptr_t value;
	int answer;

	/* The page asked about is depth bytes below the top. */
	value = reach;
	answer = exec_stack_fault_allowed(TOP, &value, soft, (uintptr_t)(TOP - depth));
	check(answer == allowed, name, "answer");
	check(value == reach_after, name, "reach after");
}

/* Runs the fault rows: the soft depth, the reach and the infinite limit. */
static void
run_fault_cases(void)
{
	/* A page at or above the reach is allowed and the reach stays. */
	fault_case("above the reach", TOP - 2 * MIB, 1 * MIB, 1 * MIB, 1, TOP - 2 * MIB);
	fault_case("at the reach", TOP - 2 * MIB, 1 * MIB, 2 * MIB, 1, TOP - 2 * MIB);
	fault_case("the top page", TOP, 8 * MIB, PAGE, 1, TOP - PAGE);

	/* The page exactly soft deep is allowed and lowers the reach. */
	fault_case("exactly soft deep", TOP - 1 * MIB, 2 * MIB, 2 * MIB, 1, TOP - 2 * MIB);
	fault_case("exactly 8 MiB deep", TOP - 7 * MIB, 8 * MIB, 8 * MIB, 1, TOP - 8 * MIB);

	/* One page below soft is refused and the reach stays. */
	fault_case("one page past soft", TOP - 1 * MIB, 2 * MIB, 2 * MIB + PAGE, 0, TOP - 1 * MIB);
	fault_case("far past soft", TOP - PAGE, 2 * MIB, 7 * MIB, 0, TOP - PAGE);

	/* A deeper reach than the soft limit keeps the pages between usable. */
	fault_case("between a deep reach and the top", TOP - 6 * MIB, 1 * MIB, 5 * MIB, 1, TOP - 6 * MIB);
	fault_case("at a deep reach", TOP - 6 * MIB, 1 * MIB, 6 * MIB, 1, TOP - 6 * MIB);
	fault_case("below a deep reach, past soft", TOP - 6 * MIB, 1 * MIB, 6 * MIB + PAGE, 0, TOP - 6 * MIB);

	/* An infinite soft limit allows the whole mapping (the most deep). */
	fault_case("infinite, deep", TOP, INFINITE, 64 * MIB, 1, TOP - 64 * MIB);
	fault_case("infinite, near the top", TOP, INFINITE, PAGE, 1, TOP - PAGE);
	fault_case("least soft, past it", TOP, 0, 128 * KIB + PAGE, 0, TOP);
	fault_case("least soft, at it", TOP, 0, 128 * KIB, 1, TOP - 128 * KIB);
}

/* Runs a sequence of faults: the reach only goes down, a refusal changes nothing. */
static void
run_fault_sequence(void)
{
	uintptr_t reach;

	reach = TOP;
	check(exec_stack_fault_allowed(TOP, &reach, 8 * MIB, TOP - 6 * MIB) == 1, "sequence", "6 MiB allowed");
	check(reach == TOP - 6 * MIB, "sequence", "reach at 6 MiB");

	/* The soft limit is lowered to 1 MiB: the touched depth still works. */
	check(exec_stack_fault_allowed(TOP, &reach, 1 * MIB, TOP - 5 * MIB) == 1, "sequence", "5 MiB after lowering");
	check(exec_stack_fault_allowed(TOP, &reach, 1 * MIB, TOP - 6 * MIB) == 1, "sequence", "6 MiB after lowering");
	check(reach == TOP - 6 * MIB, "sequence", "reach kept after lowering");

	/* A page deeper than the old reach is refused with soft 1 MiB. */
	check(exec_stack_fault_allowed(TOP, &reach, 1 * MIB, TOP - 6 * MIB - PAGE) == 0, "sequence", "7 MiB refused");
	check(reach == TOP - 6 * MIB, "sequence", "reach kept after refusal");

	/* With soft back at 8 MiB, 7.5 MiB is allowed and 8 MiB plus a page is not. */
	check(exec_stack_fault_allowed(TOP, &reach, 8 * MIB, TOP - 7 * MIB - 512 * KIB) == 1, "sequence", "7.5 MiB allowed");
	check(exec_stack_fault_allowed(TOP, &reach, 8 * MIB, TOP - 8 * MIB - PAGE) == 0, "sequence", "8 MiB plus a page refused");
	check(reach == TOP - 7 * MIB - 512 * KIB, "sequence", "reach at 7.5 MiB");
}

/* One report: the bottom reported for a mapping of the given size. */
static void
report_case(
	const char *name,
	uint64_t mapping,
	uint64_t reach_depth,
	uint64_t soft,
	uint64_t bottom_depth)
{
	uintptr_t bottom;

	bottom = exec_stack_report_bottom((uintptr_t)(TOP - mapping), TOP,
	    (uintptr_t)(TOP - reach_depth), soft);
	check(bottom == (uintptr_t)(TOP - bottom_depth), name, "bottom");
}

/* Runs the report rows. */
static void
run_report_cases(void)
{
	/* A soft limit under the mapping reports the soft depth. */
	report_case("soft under the mapping", 8 * MIB, 0, 2 * MIB, 2 * MIB);
	report_case("1 MiB soft in an 8 MiB mapping", 8 * MIB, 0, 1 * MIB, 1 * MIB);

	/* A soft limit at or over the mapping reports the whole mapping. */
	report_case("soft equals the mapping", 8 * MIB, 0, 8 * MIB, 8 * MIB);
	report_case("soft over the mapping", 8 * MIB, 0, 32 * MIB, 8 * MIB);
	report_case("infinite soft", 64 * MIB, 0, INFINITE, 64 * MIB);
	report_case("infinite soft in a small mapping", 8 * MIB, 0, INFINITE, 8 * MIB);

	/* A reach deeper than the soft limit is reported. */
	report_case("reach deeper than soft", 8 * MIB, 6 * MIB, 1 * MIB, 6 * MIB);
	report_case("reach shallower than soft", 8 * MIB, 1 * MIB, 4 * MIB, 4 * MIB);
	report_case("reach at the mapping end", 8 * MIB, 8 * MIB, 1 * MIB, 8 * MIB);

	/* A top below the depth does not wrap. */
	check(exec_stack_report_bottom(0, 1 * MIB, 1 * MIB, 8 * MIB) == 0, "small top", "bottom is the mapping start");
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

	run_soft_rows();
	run_fault_cases();
	run_fault_sequence();
	run_report_cases();

	/* The constants are the numbers of the design. */
	check(EXEC_STACK_RESERVE_MIN == 8 * MIB, "constants", "least mapping is 8 MiB");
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
