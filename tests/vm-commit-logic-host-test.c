/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the pure arithmetic of the commit books
 * (src/kern/vm/vm-commit-logic.c): the page-table accounting, the metadata
 * of a region, the price of a pin, an exec snapshot, a kern_malloc and the
 * limits with the reserve for the superuser.
 *
 * Each expected value is worked out from the rules of the design, not from
 * a run of the code.  The page-table accounting is also checked against an
 * address space model: a random sequence of map, unmap, MAP_FIXED,
 * mprotect, brk, split, merge and fork is applied, the accounting is moved
 * by the difference each step returns, and after every step it must equal
 * a count made from scratch (a sweep over the regions, and for a small
 * geometry a count of every page).
 *
 * cc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -Iinclude tests/vm-commit-logic-host-test.c src/kern/vm/vm-commit-logic.c \
 *    -o <out> && <out> [seed [steps]]
 *
 * The same check is built with -m32.
 */

#include "../src/kern/vm/vm-commit-logic.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The page size of the books, as a 64-bit number for the address arithmetic. */
#define PAGE	((uint64_t)VM_COMMIT_PAGE_SIZE)

/* Block sizes of the x86_64 table levels, in bytes. */
#define MIB2	(2ULL * 1048576ULL)
#define GIB1	(1024ULL * 1048576ULL)
#define GIB512	(512ULL * GIB1)

/* The most regions the address space model holds at once. */
#define MODEL_MAX	48U

/* The pages of the small geometry's whole address space, small enough to count one by one. */
#define SMALL_PAGES	1024U

/* The default seed of the property run and how many steps it takes. */
#define DEFAULT_SEED	0x5eed0819ULL
#define DEFAULT_STEPS	100000UL

/* The number of failed checks of the whole run. */
static unsigned failures;

/* The number of checks that ran. */
static unsigned long checks;

/*
 * How often the property run met each interesting case: a region added or
 * removed whose tables were partly shared (the difference is less than the
 * region needs alone), a region that cost nothing, the most tables the
 * model held, and the operations that took effect.  The run reports them
 * so that a run that never shares a table is noticed.
 */
static unsigned long stat_shared;
static unsigned long stat_free;
static unsigned long stat_inserts;
static unsigned long stat_removes;
static uint64_t stat_max_tables;

/* The state of the random number generator of the property run. */
static uint64_t random_state;

/*
 * One region of the address space model: the bytes [start, end), and
 * whether it holds mappings in the page tables (a region with a protection
 * or a device region).
 */
struct model_region {
	uint64_t start;
	uint64_t end;
	unsigned target;
};

/*
 * An address space as the property run sees it: the regions in address
 * order, and the table count that the run keeps by the differences of the
 * functions under test.
 */
struct model {
	struct model_region region[MODEL_MAX];
	unsigned count;
	uint64_t tables;
	struct vm_pt_shape shape;
	uint64_t universe_pages;
	unsigned small;
};

/* Forward declarations. */
static void check_u64(const char *what, uint64_t got, uint64_t want);
static void check_true(const char *what, int condition);
static uint64_t random_next(void);
static uint64_t random_below(uint64_t limit);
static void test_shapes(void);
static void test_tables_for_range(void);
static void test_add_delta(void);
static void test_remove_delta(void);
static void test_pt_pages_and_target(void);
static void test_window(void);
static void test_meta(void);
static void test_region(void);
static void test_pin(void);
static void test_exec(void);
static void test_kmalloc(void);
static void test_limits(void);
static void test_check(void);
static void test_saturation(void);
static void test_property(uint64_t seed, unsigned long steps, unsigned small);
static void model_init(struct model *model, unsigned small);
static void model_find_edges(const struct model *model, uint64_t start, uint64_t end, struct vm_pt_edge *prev, struct vm_pt_edge *next);
static int model_insert(struct model *model, uint64_t start, uint64_t end, unsigned target);
static void model_unmap(struct model *model, uint64_t start, uint64_t end);
static int model_split_at(struct model *model, uint64_t address);
static void model_protect(struct model *model, uint64_t start, uint64_t end, unsigned target);
static void model_merge(struct model *model);
static void model_brk(struct model *model, unsigned index, uint64_t pages, unsigned grow);
static int model_fork_matches(const struct model *model);
static uint64_t model_sweep_tables(const struct model *model);
static uint64_t model_brute_tables(const struct model *model);
static void model_random_range(struct model *model, uint64_t *start, uint64_t *end);
static int model_verify(const struct model *model, uint64_t seed, unsigned long step, const char *op);
static void property_note(uint64_t delta, uint64_t alone);

/* Records one comparison of two numbers; a difference is a failure. */
static void
check_u64(
	const char *what,
	uint64_t got,
	uint64_t want)
{
	/* Counts the check. */
	checks++;

	/* Reports a wrong number with both values. */
	if (got != want) {
		failures++;
		printf("FAIL %s: got %llu want %llu\n", what, (unsigned long long)got, (unsigned long long)want);
	}
}

/* Records one condition; a false one is a failure. */
static void
check_true(
	const char *what,
	int condition)
{
	/* Counts the check. */
	checks++;

	/* Reports a false condition. */
	if (!condition) {
		failures++;
		printf("FAIL %s\n", what);
	}
}

/* Steps the generator (xorshift64*) and gives 64 random bits. */
static uint64_t
random_next(void)
{
	uint64_t value;

	/* Mixes the state. */
	value = random_state;
	value ^= value >> 12;
	value ^= value << 25;
	value ^= value >> 27;
	random_state = value;

	/* Succeeded: the next 64 bits. */
	return value * 2685821657736338717ULL;
}

/* Gives a random number below limit; limit must not be 0. */
static uint64_t
random_below(
	uint64_t limit)
{
	/* The modulo bias does not matter for choosing test inputs. */
	return random_next() % limit;
}

/* Checks the table depth of each architecture. */
static void
test_shapes(void)
{
	struct vm_pt_shape shape;

	/* x86_64 has three levels: 2 MiB, 1 GiB and 512 GiB blocks. */
	shape = vm_pt_shape_for_arch(VM_PT_ARCH_X86_64);
	check_u64("x86_64 levels", shape.levels, 3);
	check_u64("x86_64 shift 1", shape.shift[0], 21);
	check_u64("x86_64 shift 2", shape.shift[1], 30);
	check_u64("x86_64 shift 3", shape.shift[2], 39);

	/* arm64 has the same three. */
	shape = vm_pt_shape_for_arch(VM_PT_ARCH_ARM64);
	check_u64("arm64 levels", shape.levels, 3);
	check_u64("arm64 shift 3", shape.shift[2], 39);

	/* riscv64 Sv39 has two. */
	shape = vm_pt_shape_for_arch(VM_PT_ARCH_RISCV64);
	check_u64("riscv64 levels", shape.levels, 2);
	check_u64("riscv64 shift 1", shape.shift[0], 21);
	check_u64("riscv64 shift 2", shape.shift[1], 30);

	/* An unknown architecture is charged as the deepest. */
	shape = vm_pt_shape_for_arch(VM_PT_ARCH_OTHER);
	check_u64("other levels", shape.levels, 3);
}

/* Checks the tables a single range needs, at the edges of each block size. */
static void
test_tables_for_range(void)
{
	struct vm_pt_shape x86;
	struct vm_pt_shape riscv;

	/* Takes the two shapes. */
	x86 = vm_pt_shape_for_arch(VM_PT_ARCH_X86_64);
	riscv = vm_pt_shape_for_arch(VM_PT_ARCH_RISCV64);

	/* An empty or reversed range needs nothing. */
	check_u64("empty", vm_pt_tables_for_range(4096, 4096, &x86), 0);
	check_u64("reversed", vm_pt_tables_for_range(8192, 4096, &x86), 0);

	/* One page needs one table of each level. */
	check_u64("one page", vm_pt_tables_for_range(0, PAGE, &x86), 3);
	check_u64("one page riscv", vm_pt_tables_for_range(0, PAGE, &riscv), 2);

	/* A whole 2 MiB block is still one leaf table. */
	check_u64("2MiB", vm_pt_tables_for_range(0, MIB2, &x86), 3);

	/* One byte past the block needs a second leaf table. */
	check_u64("2MiB+1", vm_pt_tables_for_range(0, MIB2 + 1, &x86), 4);

	/* Two pages that straddle a leaf boundary need two leaf tables. */
	check_u64("straddle 2MiB", vm_pt_tables_for_range(MIB2 - PAGE, MIB2 + PAGE, &x86), 4);

	/* A whole 1 GiB block has 512 leaf tables, one directory and one top table. */
	check_u64("1GiB", vm_pt_tables_for_range(0, GIB1, &x86), 512 + 1 + 1);

	/* Two pages that straddle a 1 GiB boundary have two tables at the two lower levels. */
	check_u64("straddle 1GiB", vm_pt_tables_for_range(GIB1 - PAGE, GIB1 + PAGE, &x86), 2 + 2 + 1);

	/* Two pages that straddle a 512 GiB boundary have two tables at every level. */
	check_u64("straddle 512GiB", vm_pt_tables_for_range(GIB512 - PAGE, GIB512 + PAGE, &x86), 2 + 2 + 2);

	/* A whole 512 GiB block. */
	check_u64("512GiB", vm_pt_tables_for_range(0, GIB512, &x86), 262144 + 512 + 1);

	/* A range that starts in the middle of a block counts from its block. */
	check_u64("middle", vm_pt_tables_for_range(MIB2 + PAGE, 3 * MIB2 - PAGE, &x86), 2 + 1 + 1);

	/* The last byte of the 64-bit space: one page at the very top. */
	check_u64("top page", vm_pt_tables_for_range(0xfffffffffffff000ULL, 0xffffffffffffffffULL, &x86), 3);

	/* The whole 64-bit space except its last byte: every block of every level. */
	check_u64("whole 64-bit", vm_pt_tables_for_range(0, 0xffffffffffffffffULL, &x86), (1ULL << 43) + (1ULL << 34) + (1ULL << 25));

	/* A range that ends at the top of the 64-bit space has no wrapped block. */
	check_u64("top block", vm_pt_tables_for_range(0xffffffffffe00000ULL, 0xffffffffffffffffULL, &x86), 3);
}

/* Checks the tables an added range needs next to its neighbours. */
static void
test_add_delta(void)
{
	struct vm_pt_shape x86;
	struct vm_pt_edge none;
	struct vm_pt_edge prev;
	struct vm_pt_edge next;

	/* Takes the shape and the absent neighbour. */
	x86 = vm_pt_shape_for_arch(VM_PT_ARCH_X86_64);
	none.present = 0;
	none.address = 0;

	/* With no neighbours the range pays for all of its tables. */
	check_u64("no neighbours", vm_pt_add_delta(&none, 0, PAGE, &none, &x86), 3);
	check_u64("null neighbours", vm_pt_add_delta(NULL, 0, PAGE, NULL, &x86), 3);

	/* A neighbour in the same leaf block shares all three levels. */
	prev.present = 1;
	prev.address = 0x1000 - 1;
	check_u64("same leaf as prev", vm_pt_add_delta(&prev, 0x1000, 0x2000, &none, &x86), 0);

	/* A next neighbour in the same leaf block shares all three levels too. */
	next.present = 1;
	next.address = 0x3000;
	check_u64("same leaf as next", vm_pt_add_delta(&none, 0x1000, 0x2000, &next, &x86), 0);

	/* A range inside one leaf block with a neighbour in that block on each side adds nothing, not minus one. */
	prev.address = 0x1000 - 1;
	next.address = 0x3000;
	check_u64("both sides same leaf", vm_pt_add_delta(&prev, 0x1000, 0x2000, &next, &x86), 0);

	/* A previous neighbour in the next leaf block over shares the two upper levels only. */
	prev.address = PAGE - 1;
	check_u64("shares upper two", vm_pt_add_delta(&prev, MIB2, MIB2 + PAGE, &none, &x86), 1);

	/* A previous neighbour in another 1 GiB block shares only the top level. */
	prev.address = PAGE - 1;
	check_u64("shares top", vm_pt_add_delta(&prev, GIB1, GIB1 + PAGE, &none, &x86), 2);

	/* A previous neighbour in another 512 GiB block shares nothing. */
	prev.address = PAGE - 1;
	check_u64("shares nothing", vm_pt_add_delta(&prev, GIB512, GIB512 + PAGE, &none, &x86), 3);

	/* A range over two leaf blocks, with one neighbour in each, adds nothing at the leaf level and nothing above. */
	prev.address = MIB2 / 2;
	next.address = 3 * MIB2 / 2 + MIB2;
	check_u64("one neighbour in each leaf", vm_pt_add_delta(&prev, MIB2 / 2 + PAGE, 3 * MIB2 / 2 + MIB2 - PAGE, &next, &x86), 1);

	/* Neighbours that share the upper levels with the range but not its leaf block. */
	prev.address = 0;
	next.address = 5 * MIB2;
	check_u64("both share upper", vm_pt_add_delta(&prev, 2 * MIB2, 3 * MIB2, &next, &x86), 1);

	/* The previous neighbour occupies the first block and the next occupies the last block of a wide range. */
	prev.address = 0;
	next.address = 7 * MIB2;
	check_u64("wide range", vm_pt_add_delta(&prev, PAGE, 8 * MIB2, &next, &x86), 6 + 0 + 0);

	/* An empty range adds nothing. */
	check_u64("empty range", vm_pt_add_delta(&none, 4096, 4096, &none, &x86), 0);

	/* A neighbour at the top of the 64-bit space. */
	prev.address = 0xffffffffffffefffULL;
	check_u64("top prev", vm_pt_add_delta(&prev, 0xfffffffffffff000ULL, 0xffffffffffffffffULL, &none, &x86), 0);
}

/* Checks that removal is priced with the neighbours of the moment, with the design's example. */
static void
test_remove_delta(void)
{
	struct vm_pt_shape x86;
	struct vm_pt_edge none;
	struct vm_pt_edge c_first;
	struct vm_pt_edge a_last;
	uint64_t a_tables;
	uint64_t c_added;
	uint64_t a_removed;

	/* Takes the shape and the absent neighbour. */
	x86 = vm_pt_shape_for_arch(VM_PT_ARCH_X86_64);
	none.present = 0;
	none.address = 0;

	/* A alone, one page at 0, has three tables. */
	a_tables = vm_pt_add_delta(&none, 0, PAGE, &none, &x86);
	check_u64("A alone", a_tables, 3);

	/* C one page at 1 GiB shares only the top table with A, so it adds two. */
	a_last.present = 1;
	a_last.address = PAGE - 1;
	c_added = vm_pt_add_delta(&a_last, GIB1, GIB1 + PAGE, &none, &x86);
	check_u64("C added next to A", c_added, 2);

	/* Removing A leaves C's three tables: A frees the two that are its alone. */
	c_first.present = 1;
	c_first.address = GIB1;
	a_removed = vm_pt_remove_delta(&none, 0, PAGE, &c_first, &x86);
	check_u64("A removed next to C", a_removed, 2);
	check_u64("tables after", a_tables + c_added - a_removed, 3);

	/* The same A removed with no neighbour frees all three, the value of a region standing alone. */
	check_u64("A removed alone", vm_pt_remove_delta(&none, 0, PAGE, &none, &x86), 3);

	/* Removing C next to A frees its two tables, whatever the time it was added. */
	check_u64("C removed next to A", vm_pt_remove_delta(&a_last, GIB1, GIB1 + PAGE, &none, &x86), 2);

	/* A middle piece between two remaining pieces of one leaf block frees nothing. */
	a_last.address = 0x1000 - 1;
	c_first.address = 0x3000;
	check_u64("middle piece", vm_pt_remove_delta(&a_last, 0x1000, 0x2000, &c_first, &x86), 0);
}

/* Checks the pages of a table count and which regions the tables are counted for. */
static void
test_pt_pages_and_target(void)
{
	/* Each table is charged two pages. */
	check_u64("pages of 0", vm_pt_pages_for_tables(0), 0);
	check_u64("pages of 1", vm_pt_pages_for_tables(1), 2);
	check_u64("pages of 7", vm_pt_pages_for_tables(7), 14);
	check_u64("pages of max", vm_pt_pages_for_tables(UINT64_MAX), UINT64_MAX);
	check_u64("pages of half+1", vm_pt_pages_for_tables((UINT64_MAX / 2) + 1), UINT64_MAX);
	check_u64("pages of half", vm_pt_pages_for_tables(UINT64_MAX / 2), UINT64_MAX - 1);

	/* An anonymous or file region with a protection holds mappings. */
	check_true("anon with prot", vm_pt_region_is_target(VM_LOGIC_BACKING_ANON, 0) == 1);
	check_true("file with prot", vm_pt_region_is_target(VM_LOGIC_BACKING_FILE, 0) == 1);

	/* PROT_NONE holds none. */
	check_true("anon PROT_NONE", vm_pt_region_is_target(VM_LOGIC_BACKING_ANON, 1) == 0);
	check_true("file PROT_NONE", vm_pt_region_is_target(VM_LOGIC_BACKING_FILE, 1) == 0);

	/* A device region holds mappings whatever its protection. */
	check_true("device with prot", vm_pt_region_is_target(VM_LOGIC_BACKING_DEVICE, 0) == 1);
	check_true("device PROT_NONE", vm_pt_region_is_target(VM_LOGIC_BACKING_DEVICE, 1) == 1);
}

/* Checks the leaf tables of the stack window. */
static void
test_window(void)
{
	struct vm_pt_window window;

	/* The x86_64 window: 32 slots a table and 32 more for the cache and the retire batch. */
	window.slots_per_table = VM_PT_WINDOW_X86_64_SLOTS_PER_TABLE;
	window.extra_slots = VM_PT_WINDOW_X86_64_EXTRA_SLOTS;
	check_u64("window slots", window.slots_per_table, 32);
	check_u64("window extra", window.extra_slots, 32);

	/* No task still needs the 32 extra slots, one table. */
	check_u64("window 0", vm_pt_window_tables(0, &window), 1);

	/* 32 tasks and 32 extra slots fill two tables exactly. */
	check_u64("window 32", vm_pt_window_tables(32, &window), 2);

	/* One more task needs a third table. */
	check_u64("window 33", vm_pt_window_tables(33, &window), 3);

	/* One task more than the first table: 1 + 32 = 33 slots, two tables. */
	check_u64("window 1", vm_pt_window_tables(1, &window), 2);

	/* 96 tasks and 32 extra slots: exactly four tables. */
	check_u64("window 96", vm_pt_window_tables(96, &window), 4);
	check_u64("window 97", vm_pt_window_tables(97, &window), 5);

	/* The window grows by the missing tables and never shrinks. */
	check_u64("add none", vm_pt_window_tables_to_add(3, 33, &window), 0);
	check_u64("add one", vm_pt_window_tables_to_add(2, 33, &window), 1);
	check_u64("add three", vm_pt_window_tables_to_add(0, 33, &window), 3);
	check_u64("keep larger", vm_pt_window_tables_to_add(10, 33, &window), 0);

	/* The largest task count saturates instead of wrapping to a small table count. */
	check_u64("window max", vm_pt_window_tables(UINT64_MAX, &window), (UINT64_MAX / 32) + 1);

	/* A window with no slot per table cannot be sized. */
	window.slots_per_table = 0;
	check_u64("window zero slots", vm_pt_window_tables(5, &window), UINT64_MAX);
}

/* Checks the slabs a pool is charged. */
static void
test_meta(void)
{
	/* An empty pool is free. */
	check_u64("meta 0 0", vm_commit_meta_charge(0, 0, VM_META_PAGE_PER_SLAB), 0);

	/* One reserved record needs a slab; a slab of 32 holds up to 32. */
	check_u64("meta 1", vm_commit_meta_charge(1, 0, VM_META_PAGE_PER_SLAB), 1);
	check_u64("meta 32", vm_commit_meta_charge(32, 0, VM_META_PAGE_PER_SLAB), 1);
	check_u64("meta 33", vm_commit_meta_charge(33, 0, VM_META_PAGE_PER_SLAB), 2);

	/* The private-page pool holds 24 to a slab. */
	check_u64("meta private 24", vm_commit_meta_charge(24, 0, VM_META_PRIVATE_PER_SLAB), 1);
	check_u64("meta private 25", vm_commit_meta_charge(25, 0, VM_META_PRIVATE_PER_SLAB), 2);
	check_u64("meta private 48", vm_commit_meta_charge(48, 0, VM_META_PRIVATE_PER_SLAB), 2);
	check_u64("meta private 49", vm_commit_meta_charge(49, 0, VM_META_PRIVATE_PER_SLAB), 3);

	/* The charge is the larger, not the sum, of the reservation and the slabs that exist. */
	check_u64("meta slabs larger", vm_commit_meta_charge(33, 5, VM_META_PAGE_PER_SLAB), 5);
	check_u64("meta slabs smaller", vm_commit_meta_charge(33, 1, VM_META_PAGE_PER_SLAB), 2);
	check_u64("meta slabs equal", vm_commit_meta_charge(33, 2, VM_META_PAGE_PER_SLAB), 2);
	check_u64("meta slabs without slots", vm_commit_meta_charge(0, 3, VM_META_PAGE_PER_SLAB), 3);

	/* A pool with no record size counts one record to a slab. */
	check_u64("meta per_slab 0", vm_commit_meta_charge(7, 0, 0), 7);

	/* The largest reservation does not wrap. */
	check_u64("meta max", vm_commit_meta_charge(UINT64_MAX, 0, VM_META_PAGE_PER_SLAB), (UINT64_MAX / 32) + 1);

	/* A pool overruns when it has more slabs than the reservation fills. */
	check_true("overrun none", vm_commit_meta_overrun(32, 1, VM_META_PAGE_PER_SLAB) == 0);
	check_true("overrun one", vm_commit_meta_overrun(32, 2, VM_META_PAGE_PER_SLAB) == 1);
	check_true("overrun empty", vm_commit_meta_overrun(0, 1, VM_META_PAGE_PER_SLAB) == 1);
	check_true("overrun under", vm_commit_meta_overrun(33, 1, VM_META_PAGE_PER_SLAB) == 0);
	check_true("overrun per_slab 0", vm_commit_meta_overrun(7, 8, 0) == 1);
}

/* Fills the input of a region check. */
static void
region_input(
	struct vm_region_charge_input *input,
	enum vm_logic_backing backing,
	unsigned shared,
	unsigned snapshot,
	uint64_t size,
	uint64_t commit_size)
{
	/* Stores the attributes. */
	input->backing = backing;
	input->shared = shared;
	input->snapshot = snapshot;
	input->size = size;
	input->commit_size = commit_size;
}

/* Checks the row of the region table that each kind of region falls in. */
static void
test_region(void)
{
	struct vm_region_charge_input input;
	struct vm_region_slots slots;

	/* An anonymous private region reserves what is charged to the commit. */
	region_input(&input, VM_LOGIC_BACKING_ANON, 0, 0, 16 * PAGE, 8 * PAGE);
	slots = vm_region_charge(&input);
	check_u64("anon private class", slots.meta_class, VM_META_CLASS_R);
	check_u64("anon private pages", slots.page_slots, 8);
	check_u64("anon private privates", slots.private_slots, 8);

	/* A PROT_NONE anonymous region (no commit) reserves nothing, though it is of class R. */
	region_input(&input, VM_LOGIC_BACKING_ANON, 0, 0, 16 * PAGE, 0);
	slots = vm_region_charge(&input);
	check_u64("anon none class", slots.meta_class, VM_META_CLASS_R);
	check_u64("anon none pages", slots.page_slots, 0);
	check_u64("anon none privates", slots.private_slots, 0);

	/* An anonymous shared region reserves a mapping record for every page and no private record. */
	region_input(&input, VM_LOGIC_BACKING_ANON, 1, 0, 16 * PAGE, 16 * PAGE);
	slots = vm_region_charge(&input);
	check_u64("anon shared class", slots.meta_class, VM_META_CLASS_R);
	check_u64("anon shared pages", slots.page_slots, 16);
	check_u64("anon shared privates", slots.private_slots, 0);

	/* An anonymous shared region with no commit still reserves for its size. */
	region_input(&input, VM_LOGIC_BACKING_ANON, 1, 0, 16 * PAGE, 0);
	slots = vm_region_charge(&input);
	check_u64("anon shared nocommit pages", slots.page_slots, 16);

	/* A device region reserves a mapping record for every page. */
	region_input(&input, VM_LOGIC_BACKING_DEVICE, 0, 0, 16 * PAGE, 0);
	slots = vm_region_charge(&input);
	check_u64("device class", slots.meta_class, VM_META_CLASS_R);
	check_u64("device pages", slots.page_slots, 16);
	check_u64("device privates", slots.private_slots, 0);
	region_input(&input, VM_LOGIC_BACKING_DEVICE, 1, 0, 16 * PAGE, 0);
	slots = vm_region_charge(&input);
	check_u64("device shared pages", slots.page_slots, 16);

	/* A writable private file mapping reserves both records for its whole size. */
	region_input(&input, VM_LOGIC_BACKING_FILE, 0, 0, 16 * PAGE, 16 * PAGE);
	slots = vm_region_charge(&input);
	check_u64("file private commit class", slots.meta_class, VM_META_CLASS_R);
	check_u64("file private commit pages", slots.page_slots, 16);
	check_u64("file private commit privates", slots.private_slots, 16);

	/* A snapshot region reserves the mapping records only. */
	region_input(&input, VM_LOGIC_BACKING_FILE, 0, 1, 16 * PAGE, 0);
	slots = vm_region_charge(&input);
	check_u64("file snapshot class", slots.meta_class, VM_META_CLASS_R);
	check_u64("file snapshot pages", slots.page_slots, 16);
	check_u64("file snapshot privates", slots.private_slots, 0);

	/* A shared file mapping with a snapshot is also priced as a snapshot. */
	region_input(&input, VM_LOGIC_BACKING_FILE, 1, 1, 16 * PAGE, 0);
	slots = vm_region_charge(&input);
	check_u64("file shared snapshot class", slots.meta_class, VM_META_CLASS_R);
	check_u64("file shared snapshot pages", slots.page_slots, 16);
	check_u64("file shared snapshot privates", slots.private_slots, 0);

	/* A committed private file region with a snapshot is priced by the earlier row. */
	region_input(&input, VM_LOGIC_BACKING_FILE, 0, 1, 16 * PAGE, 16 * PAGE);
	slots = vm_region_charge(&input);
	check_u64("file commit snapshot privates", slots.private_slots, 16);

	/* Any other file region is class F and reserves nothing. */
	region_input(&input, VM_LOGIC_BACKING_FILE, 0, 0, 16 * PAGE, 0);
	slots = vm_region_charge(&input);
	check_u64("file private nocommit class", slots.meta_class, VM_META_CLASS_F);
	check_u64("file private nocommit pages", slots.page_slots, 0);
	check_u64("file private nocommit privates", slots.private_slots, 0);
	region_input(&input, VM_LOGIC_BACKING_FILE, 1, 0, 16 * PAGE, 0);
	slots = vm_region_charge(&input);
	check_u64("file shared class", slots.meta_class, VM_META_CLASS_F);
	check_u64("file shared pages", slots.page_slots, 0);
	check_u64("file shared privates", slots.private_slots, 0);

	/* A shared file mapping is never priced as a committed private one. */
	region_input(&input, VM_LOGIC_BACKING_FILE, 1, 0, 16 * PAGE, 16 * PAGE);
	slots = vm_region_charge(&input);
	check_u64("file shared commit class", slots.meta_class, VM_META_CLASS_F);

	/* A size that is not a whole page counts the partial page. */
	region_input(&input, VM_LOGIC_BACKING_ANON, 0, 0, PAGE + 1, PAGE + 1);
	slots = vm_region_charge(&input);
	check_u64("partial anon pages", slots.page_slots, 2);
	check_u64("partial anon privates", slots.private_slots, 2);
	region_input(&input, VM_LOGIC_BACKING_ANON, 1, 0, PAGE + 1, 0);
	slots = vm_region_charge(&input);
	check_u64("partial shared pages", slots.page_slots, 2);
	region_input(&input, VM_LOGIC_BACKING_DEVICE, 0, 0, 1, 0);
	slots = vm_region_charge(&input);
	check_u64("one byte device pages", slots.page_slots, 1);
	region_input(&input, VM_LOGIC_BACKING_FILE, 0, 0, 2 * PAGE - 1, 1);
	slots = vm_region_charge(&input);
	check_u64("partial file pages", slots.page_slots, 2);
	check_u64("partial file privates", slots.private_slots, 2);
	region_input(&input, VM_LOGIC_BACKING_FILE, 0, 1, 3 * PAGE - 1, 0);
	slots = vm_region_charge(&input);
	check_u64("partial snapshot pages", slots.page_slots, 3);

	/* A region of no size reserves nothing. */
	region_input(&input, VM_LOGIC_BACKING_ANON, 1, 0, 0, 0);
	slots = vm_region_charge(&input);
	check_u64("empty region pages", slots.page_slots, 0);

	/* The largest region counts every page without wrapping. */
	region_input(&input, VM_LOGIC_BACKING_ANON, 1, 0, UINT64_MAX, 0);
	slots = vm_region_charge(&input);
	check_u64("huge region pages", slots.page_slots, (UINT64_MAX / PAGE) + 1);
}

/* Checks the four prices of a pin and that the pool matters only for a private page. */
static void
test_pin(void)
{
	struct vm_pin_amount amount;

	/* A private page whose record is in an R pool: the page and its reserved record. */
	amount = vm_pin_charge(VM_PIN_PAGE_PRIVATE, VM_META_CLASS_R);
	check_u64("private R pin", amount.pin_pages, 1);
	check_u64("private R slot", amount.private_slots, 1);

	/* A private page whose record is in an F pool: the page and the slab of the record, and no slot. */
	amount = vm_pin_charge(VM_PIN_PAGE_PRIVATE, VM_META_CLASS_F);
	check_u64("private F pin", amount.pin_pages, 2);
	check_u64("private F slot", amount.private_slots, 0);

	/* An object page: the page and the slab of its descriptor, whichever pool. */
	amount = vm_pin_charge(VM_PIN_PAGE_OBJECT, VM_META_CLASS_R);
	check_u64("object R pin", amount.pin_pages, 2);
	check_u64("object R slot", amount.private_slots, 0);
	amount = vm_pin_charge(VM_PIN_PAGE_OBJECT, VM_META_CLASS_F);
	check_u64("object F pin", amount.pin_pages, 2);
	check_u64("object F slot", amount.private_slots, 0);

	/* A device page is not RAM and costs nothing. */
	amount = vm_pin_charge(VM_PIN_PAGE_DEVICE, VM_META_CLASS_R);
	check_u64("device R pin", amount.pin_pages, 0);
	check_u64("device R slot", amount.private_slots, 0);
	amount = vm_pin_charge(VM_PIN_PAGE_DEVICE, VM_META_CLASS_F);
	check_u64("device F pin", amount.pin_pages, 0);
	check_u64("device F slot", amount.private_slots, 0);
}

/* Checks the price of an exec snapshot range. */
static void
test_exec(void)
{
	/* An empty range pins nothing. */
	check_u64("exec empty", vm_exec_charge(0, 0), 0);
	check_u64("exec empty at offset", vm_exec_charge(12345, 0), 0);

	/* A page or part of one is charged twice: the page and its descriptor's slab. */
	check_u64("exec 1 byte", vm_exec_charge(0, 1), 2);
	check_u64("exec 1 page", vm_exec_charge(0, PAGE), 2);
	check_u64("exec page + 1", vm_exec_charge(0, PAGE + 1), 4);
	check_u64("exec 2 pages", vm_exec_charge(0, 2 * PAGE), 4);

	/* The pages are counted from the page that holds the first byte. */
	check_u64("exec last byte of page", vm_exec_charge(PAGE - 1, 1), 2);
	check_u64("exec across a boundary", vm_exec_charge(PAGE - 1, 2), 4);
	check_u64("exec aligned page", vm_exec_charge(PAGE, PAGE), 2);
	check_u64("exec unaligned page", vm_exec_charge(1, PAGE), 4);
	check_u64("exec unaligned whole", vm_exec_charge(1, PAGE - 1), 2);
	check_u64("exec ten pages", vm_exec_charge(3 * PAGE, 10 * PAGE), 20);

	/* The far end of the offset space is counted without wrapping. */
	check_u64("exec near the top", vm_exec_charge(UINT64_MAX - 10, 100), 2);
	check_u64("exec top page", vm_exec_charge(0xfffffffffffff000ULL, PAGE), 2);
	check_u64("exec whole space", vm_exec_charge(0, UINT64_MAX), 2 * ((UINT64_MAX / PAGE) + 1));
}

/* Checks the book and pages of a kern_malloc of the page path at the page boundary. */
static void
test_kmalloc(void)
{
	struct vm_kmalloc_charge charge;

	/* Inside a token, a block of exactly one page with its header comes from the budget. */
	charge = vm_kmalloc_charge_pages(PAGE - 64, 64, 1);
	check_u64("token exact kind", charge.kind, VM_KMALLOC_CHARGE_TOKEN_BUDGET);
	check_u64("token exact pages", charge.pages, 1);

	/* One byte more spills into the kernel's book, as two pages. */
	charge = vm_kmalloc_charge_pages(PAGE - 63, 64, 1);
	check_u64("token over kind", charge.kind, VM_KMALLOC_CHARGE_KERNEL);
	check_u64("token over pages", charge.pages, 2);

	/* One byte less is still inside the budget. */
	charge = vm_kmalloc_charge_pages(PAGE - 65, 64, 1);
	check_u64("token under kind", charge.kind, VM_KMALLOC_CHARGE_TOKEN_BUDGET);
	check_u64("token under pages", charge.pages, 1);

	/* An allocation of no bytes still holds its header. */
	charge = vm_kmalloc_charge_pages(0, 64, 1);
	check_u64("token zero kind", charge.kind, VM_KMALLOC_CHARGE_TOKEN_BUDGET);

	/* Outside a token the same sizes are charged to the kernel. */
	charge = vm_kmalloc_charge_pages(PAGE - 64, 64, 0);
	check_u64("plain exact kind", charge.kind, VM_KMALLOC_CHARGE_KERNEL);
	check_u64("plain exact pages", charge.pages, 1);
	charge = vm_kmalloc_charge_pages(PAGE - 63, 64, 0);
	check_u64("plain over pages", charge.pages, 2);
	charge = vm_kmalloc_charge_pages(0, 64, 0);
	check_u64("plain zero pages", charge.pages, 1);

	/* The charge follows the pages that size and header span, up and down by one byte. */
	charge = vm_kmalloc_charge_pages(2 * PAGE - 64, 64, 0);
	check_u64("two pages exact", charge.pages, 2);
	charge = vm_kmalloc_charge_pages(2 * PAGE - 63, 64, 0);
	check_u64("two pages plus one", charge.pages, 3);
	charge = vm_kmalloc_charge_pages(2 * PAGE - 65, 64, 0);
	check_u64("two pages minus one", charge.pages, 2);

	/* A big allocation inside a token is still the kernel's. */
	charge = vm_kmalloc_charge_pages(5 * PAGE, 64, 1);
	check_u64("token big kind", charge.kind, VM_KMALLOC_CHARGE_KERNEL);
	check_u64("token big pages", charge.pages, 6);

	/* A size at the end of the 64-bit space does not wrap to a small charge. */
	charge = vm_kmalloc_charge_pages(UINT64_MAX, 64, 1);
	check_u64("max size kind", charge.kind, VM_KMALLOC_CHARGE_KERNEL);
	check_u64("max size pages", charge.pages, (UINT64_MAX / PAGE) + 1);
	charge = vm_kmalloc_charge_pages(UINT64_MAX - 63, 64, 0);
	check_u64("max exact pages", charge.pages, (UINT64_MAX / PAGE) + 1);
	charge = vm_kmalloc_charge_pages(UINT64_MAX - 64, 64, 0);
	check_u64("max minus one pages", charge.pages, (UINT64_MAX / PAGE) + 1);
}

/* Checks Wmin, T, P and the reserve for the superuser at the three machines of the design. */
static void
test_limits(void)
{
	struct vm_commit_limits limits;

	/* 8 GiB, 4161 pages of reserve: Wmin 512 MiB, root 256 MiB of T and 64 MiB of P. */
	limits = vm_commit_limits_from_reserve(2097152, 4161, 0, 2097152);
	check_u64("8G t", limits.t_limit, 2097152 - 4161);
	check_u64("8G wmin", limits.wmin, 131072);
	check_u64("8G p", limits.p_limit, 2097152 - 4161 - 131072);
	check_u64("8G root t", limits.root_t, 65536);
	check_u64("8G root p", limits.root_p, 16384);

	/* 2 GiB, 3329 pages: Wmin is a sixteenth, 128 MiB; root 64 MiB and 16 MiB. */
	limits = vm_commit_limits_from_reserve(524288, 3329, 0, 524288);
	check_u64("2G t", limits.t_limit, 524288 - 3329);
	check_u64("2G wmin", limits.wmin, 32768);
	check_u64("2G p", limits.p_limit, 524288 - 3329 - 32768);
	check_u64("2G root t", limits.root_t, 16384);
	check_u64("2G root p", limits.root_p, 4096);

	/* 512 MiB, 737 pages: Wmin is the floor of 32 MiB, which a sixteenth equals; root is the floor too. */
	limits = vm_commit_limits_from_reserve(131072, 737, 0, 131072);
	check_u64("512M t", limits.t_limit, 131072 - 737);
	check_u64("512M wmin", limits.wmin, 8192);
	check_u64("512M p", limits.p_limit, 131072 - 737 - 8192);
	check_u64("512M root t", limits.root_t, 8192);
	check_u64("512M root p", limits.root_p, 2048);

	/* Swap raises T only. */
	limits = vm_commit_limits_from_reserve(131072, 737, 1000, 131072);
	check_u64("swap t", limits.t_limit, 131072 - 737 + 1000);
	check_u64("swap p", limits.p_limit, 131072 - 737 - 8192);
	check_u64("swap wmin", limits.wmin, 8192);

	/* A big swap raises the share of the superuser's T only to 256 MiB. */
	limits = vm_commit_limits_from_reserve(2097152, 4161, 8388608, 2097152);
	check_u64("big swap t", limits.t_limit, 2097152 - 4161 + 8388608);
	check_u64("big swap root t", limits.root_t, 65536);

	/* A small machine: Wmin at 32 MiB is capped at half of what is left, and the share of root at a quarter of the limit. */
	limits = vm_commit_limits_from_reserve(20000, 737, 0, 20000);
	check_u64("small t", limits.t_limit, 19263);
	check_u64("small wmin", limits.wmin, 8192);
	check_u64("small p", limits.p_limit, 19263 - 8192);
	check_u64("small root t", limits.root_t, 19263 / 4);
	check_u64("small root p", limits.root_p, (19263 / 4) / 4);

	/* A machine so small that Wmin is capped at half. */
	limits = vm_commit_limits_from_reserve(10000, 737, 0, 10000);
	check_u64("tiny wmin", limits.wmin, (10000 - 737) / 2);
	check_u64("tiny p", limits.p_limit, (10000 - 737) - ((10000 - 737) / 2));

	/* The share of P is capped at a quarter of P, when that is less than a quarter of root's T share. */
	limits = vm_commit_limits_from_reserve(131072, 737, 0, 8192 * 32);
	check_u64("ram larger wmin", limits.wmin, 16384);
	limits = vm_commit_limits_from_reserve(100000, 99000, 0, 1000000);
	check_u64("tight t", limits.t_limit, 1000);
	check_u64("tight wmin", limits.wmin, 500);
	check_u64("tight p", limits.p_limit, 500);
	check_u64("tight root t", limits.root_t, 250);
	check_u64("tight root p", limits.root_p, 62);

	/* With a big swap T is large but P is not: the share of P is capped at a quarter of P. */
	limits = vm_commit_limits_from_reserve(12000, 737, 1000000, 12000);
	check_u64("swap small p wmin", limits.wmin, 5631);
	check_u64("swap small p", limits.p_limit, 11263 - 5631);
	check_u64("swap small root t", limits.root_t, 8192);
	check_u64("swap small root p", limits.root_p, (11263 - 5631) / 4);

	/* Wmin of the whole range: a sixteenth, at least 32 MiB, at most half of the usable memory. */
	check_u64("wmin sixteenth", vm_commit_wmin(1048576, 1048576, 4096), 65536);
	check_u64("wmin floor", vm_commit_wmin(1000, 1000000, 4096), 8192);
	check_u64("wmin cap", vm_commit_wmin(1048576, 10000, 4000), 3000);
	check_u64("wmin exact floor", vm_commit_wmin(131072, 131072, 0), 8192);
	check_u64("wmin one above floor", vm_commit_wmin(131072 + 16, 131072 + 16, 0), 8193);

	/* A reserve larger than R0 leaves nothing to hand out. */
	limits = vm_commit_limits_from_reserve(100, 737, 0, 100);
	check_u64("no ram t", limits.t_limit, 0);
	check_u64("no ram p", limits.p_limit, 0);
	check_u64("no ram wmin", limits.wmin, 0);
	check_u64("no ram root t", limits.root_t, 0);
	check_u64("no ram root p", limits.root_p, 0);

	/* A swap can lift T above an R0 that is under the reserve. */
	limits = vm_commit_limits_from_reserve(100, 737, 1000, 100);
	check_u64("swap over small t", limits.t_limit, 363);
	check_u64("swap over small p", limits.p_limit, 0);

	/* The largest numbers saturate instead of wrapping. */
	limits = vm_commit_limits_from_reserve(UINT64_MAX, 0, UINT64_MAX, UINT64_MAX);
	check_u64("max t", limits.t_limit, UINT64_MAX);
}

/* Fills the limits of the check cases. */
static struct vm_commit_limits
check_limits(void)
{
	struct vm_commit_limits limits;

	/* T 1000, P 600, with 100 and 50 kept for the superuser. */
	limits.t_limit = 1000;
	limits.p_limit = 600;
	limits.wmin = 0;
	limits.root_t = 100;
	limits.root_p = 50;

	/* Succeeded: the limits. */
	return limits;
}

/* Checks the answers for an ordinary user and for the superuser at the edges. */
static void
test_check(void)
{
	struct vm_commit_limits limits;
	unsigned refused;

	/* Takes the limits. */
	limits = check_limits();

	/* An ordinary user may reserve up to T less the reserve, and no more. */
	refused = 7;
	check_u64("user anon 900", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 900, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("user anon 900 refused", refused, 0);
	check_u64("user anon 901", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 901, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("user anon 901 refused", refused, 1);

	/* A request past T itself is refused for the superuser too, so the reserve is not the reason. */
	check_u64("user anon 1001", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 1001, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("user anon 1001 refused", refused, 0);

	/* The superuser may reserve up to T. */
	check_u64("priv anon 1000", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 1000, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("priv anon 1000 refused", refused, 0);
	check_u64("priv anon 1001", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 1001, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("priv anon 901", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 901, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("priv anon 901 refused", refused, 0);

	/* The total counts the anonymous reservation and the pinned book. */
	check_u64("user total 900", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 500, 300, 100, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("user total 901", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 500, 300, 101, 0, &refused), VM_COMMIT_CHECK_OVER_T);

	/* An ordinary user may pin up to P less the reserve. */
	check_u64("user pin 550", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 0, 550, &refused), VM_COMMIT_CHECK_OK);
	check_u64("user pin 551", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 0, 551, &refused), VM_COMMIT_CHECK_OVER_P);
	check_u64("user pin 551 refused", refused, 1);

	/* The superuser may pin up to P and no more. */
	check_u64("priv pin 600", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 0, 600, &refused), VM_COMMIT_CHECK_OK);
	check_u64("priv pin 601", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 0, 601, &refused), VM_COMMIT_CHECK_OVER_P);
	check_u64("priv pin 551", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 0, 551, &refused), VM_COMMIT_CHECK_OK);

	/* A pin counts what is already pinned. */
	check_u64("user pin after pinned", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 500, 0, 50, &refused), VM_COMMIT_CHECK_OK);
	check_u64("user pin after pinned over", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 500, 0, 51, &refused), VM_COMMIT_CHECK_OVER_P);

	/* T is asked before P when both are over. */
	check_u64("both over", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 500, 100, 0, 550, &refused), VM_COMMIT_CHECK_OVER_T);

	/* A request that pins nothing is not refused for P, even when pinned already passed what a user may pin. */
	check_u64("anon after the reserve was used by priv", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 580, 10, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("anon after pinned over p", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 700, 10, 0, &refused), VM_COMMIT_CHECK_OK);

	/* A request for nothing is allowed even when the books are full. */
	check_u64("nothing at full", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 1000, 0, 0, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("nothing at full refused", refused, 0);

	/* The refusal flag may be left out. */
	check_u64("no flag", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 901, 0, NULL), VM_COMMIT_CHECK_OVER_T);

	/* Counts that do not fit stop at the maximum and are refused. */
	check_u64("add max anon", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, UINT64_MAX, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("anon max plus one", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, UINT64_MAX, 0, 1, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("pinned max plus one", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, UINT64_MAX, 0, 1, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("anon pinned sum wraps", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, UINT64_MAX / 2 + 1, UINT64_MAX / 2 + 1, 1, 0, &refused), VM_COMMIT_CHECK_OVER_T);

	/* A reserve larger than the limit leaves a user nothing. */
	limits.root_t = 2000;
	check_u64("reserve over limit", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 1, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("reserve over limit, priv", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 1, 0, &refused), VM_COMMIT_CHECK_OK);

	/* A shrink of T fits when what is handed out fits the new limit. */
	check_true("fits", vm_commit_total_fits(500, 500, 1000) == 1);
	check_true("fits over", vm_commit_total_fits(500, 501, 1000) == 0);
	check_true("fits zero", vm_commit_total_fits(0, 0, 0) == 1);
	check_true("fits wrap", vm_commit_total_fits(UINT64_MAX, 1, UINT64_MAX - 1) == 0);
	check_true("fits max", vm_commit_total_fits(UINT64_MAX, 1, UINT64_MAX) == 1);
}

/* Checks that the products and sums at the ends of the 64-bit range stop instead of wrapping. */
static void
test_saturation(void)
{
	struct vm_pt_shape x86;
	struct vm_pt_edge none;
	struct vm_pt_edge last;

	/* Takes the shape and a neighbour at the last byte of the space. */
	x86 = vm_pt_shape_for_arch(VM_PT_ARCH_X86_64);
	none.present = 0;
	none.address = 0;
	last.present = 1;
	last.address = UINT64_MAX;

	/* A previous neighbour at the last byte of memory shares the block of a range just under it. */
	check_u64("prev at 2^64-1", vm_pt_add_delta(&last, 0xfffffffffffff000ULL, 0xffffffffffffffffULL, &none, &x86), 0);

	/* A next neighbour at the very first byte shares with a range of the first page. */
	last.address = 0;
	check_u64("next at 0", vm_pt_add_delta(&none, 0, PAGE, &last, &x86), 0);
}

/* Notes whether a difference was less than the region needs alone, which means a table was shared. */
static void
property_note(
	uint64_t delta,
	uint64_t alone)
{
	/* A difference of nothing, and one below the lone count, are the cases the run must meet. */
	if (delta == 0)
		stat_free++;
	if (delta < alone)
		stat_shared++;
}

/* Sets an address space model to empty, with a real shape or the small one. */
static void
model_init(
	struct model *model,
	unsigned small)
{
	/* Starts empty. */
	memset(model, 0, sizeof(*model));
	model->small = small;

	/* The small geometry has blocks of 4, 16 and 64 pages, so a count of every page is possible. */
	if (small != 0) {
		model->shape.levels = 3;
		model->shape.shift[0] = 14;
		model->shape.shift[1] = 16;
		model->shape.shift[2] = 18;
		model->universe_pages = SMALL_PAGES;
		return;
	}

	/* The real geometry is that of x86_64, with a user space of 2^47 bytes. */
	model->shape = vm_pt_shape_for_arch(VM_PT_ARCH_X86_64);
	model->universe_pages = (1ULL << 47) / PAGE;
}

/*
 * Finds the nearest regions that hold mappings on each side of a range.
 *
 * Regions that overlap the range itself are not neighbours; the caller has
 * taken the range out of the model or has not put it in yet.
 */
static void
model_find_edges(
	const struct model *model,
	uint64_t start,
	uint64_t end,
	struct vm_pt_edge *prev,
	struct vm_pt_edge *next)
{
	unsigned i;

	/* Starts with no neighbour. */
	prev->present = 0;
	prev->address = 0;
	next->present = 0;
	next->address = 0;

	/* Looks for the last region before the range and the first after it. */
	for (i = 0;
	     i < model->count;
	     i++) {
		if (model->region[i].target == 0)
			continue;
		if (model->region[i].end <= start) {
			prev->present = 1;
			prev->address = model->region[i].end - 1;
			continue;
		}
		if (model->region[i].start >= end && next->present == 0) {
			next->present = 1;
			next->address = model->region[i].start;
		}
	}
}

/* Puts a region into the model in address order and adds its tables; 0 when it overlaps or the model is full. */
static int
model_insert(
	struct model *model,
	uint64_t start,
	uint64_t end,
	unsigned target)
{
	struct vm_pt_edge prev;
	struct vm_pt_edge next;
	uint64_t delta;
	unsigned i;
	unsigned at;

	/* A full model takes no more regions. */
	if (model->count >= MODEL_MAX)
		return 0;

	/* Finds the place and refuses an overlap. */
	at = model->count;
	for (i = 0;
	     i < model->count;
	     i++) {
		if (model->region[i].end > start && model->region[i].start < end)
			return 0;
		if (model->region[i].start >= end && at == model->count)
			at = i;
	}

	/* Counts the tables the region adds, next to the regions that hold mappings. */
	if (target != 0) {
		model_find_edges(model, start, end, &prev, &next);
		delta = vm_pt_add_delta(&prev, start, end, &next, &model->shape);
		model->tables += delta;
		property_note(delta, vm_pt_tables_for_range(start, end, &model->shape));
		stat_inserts++;
		if (model->tables > stat_max_tables)
			stat_max_tables = model->tables;
	}

	/* Makes room and stores the region. */
	memmove(&model->region[at + 1], &model->region[at], (model->count - at) * sizeof(model->region[0]));
	model->region[at].start = start;
	model->region[at].end = end;
	model->region[at].target = target;
	model->count++;

	/* Succeeded: the region is in. */
	return 1;
}

/*
 * Takes the bytes [start, end) out of the model, a region at a time from
 * the front, and returns the tables of each piece with the neighbours of
 * that moment.
 */
static void
model_unmap(
	struct model *model,
	uint64_t start,
	uint64_t end)
{
	struct vm_pt_edge prev;
	struct vm_pt_edge next;
	struct model_region old;
	uint64_t piece_start;
	uint64_t piece_end;
	uint64_t freed;
	unsigned i;

	/* Takes pieces out until no region overlaps the range. */
	for (;;) {
		/* Finds the first region that overlaps the range. */
		for (i = 0;
		     i < model->count;
		     i++) {
			if (model->region[i].end > start && model->region[i].start < end)
				break;
		}
		if (i == model->count)
			return;

		/* Cuts the piece out of the region, leaving the parts on each side. */
		old = model->region[i];
		piece_start = old.start > start ? old.start : start;
		piece_end = old.end < end ? old.end : end;
		if (old.start < piece_start && piece_end < old.end) {
			if (model->count >= MODEL_MAX)
				return;
			memmove(&model->region[i + 2], &model->region[i + 1], (model->count - i - 1) * sizeof(model->region[0]));
			model->region[i].end = piece_start;
			model->region[i + 1].start = piece_end;
			model->region[i + 1].end = old.end;
			model->region[i + 1].target = old.target;
			model->count++;
		} else if (old.start < piece_start) {
			model->region[i].end = piece_start;
		} else if (piece_end < old.end) {
			model->region[i].start = piece_end;
		} else {
			memmove(&model->region[i], &model->region[i + 1], (model->count - i - 1) * sizeof(model->region[0]));
			model->count--;
		}

		/* Gives back the tables the piece held alone, with the neighbours that remain now. */
		if (old.target != 0) {
			model_find_edges(model, piece_start, piece_end, &prev, &next);
			freed = vm_pt_remove_delta(&prev, piece_start, piece_end, &next, &model->shape);
			property_note(freed, vm_pt_tables_for_range(piece_start, piece_end, &model->shape));
			stat_removes++;
			if (freed > model->tables) {
				printf("FAIL model: freed %llu of %llu tables\n", (unsigned long long)freed, (unsigned long long)model->tables);
				failures++;
				model->tables = 0;
			} else {
				model->tables -= freed;
			}
		}
	}
}

/* Splits the region that holds address, so that a boundary falls at address; 0 when the model is full. */
static int
model_split_at(
	struct model *model,
	uint64_t address)
{
	unsigned i;

	/* Looks for a region that contains the address strictly inside. */
	for (i = 0;
	     i < model->count;
	     i++) {
		if (model->region[i].start < address && address < model->region[i].end)
			break;
	}
	if (i == model->count)
		return 1;
	if (model->count >= MODEL_MAX)
		return 0;

	/* A split changes no table, because the bytes mapped stay the same. */
	memmove(&model->region[i + 2], &model->region[i + 1], (model->count - i - 1) * sizeof(model->region[0]));
	model->region[i + 1] = model->region[i];
	model->region[i].end = address;
	model->region[i + 1].start = address;
	model->count++;

	/* Succeeded: a boundary at address. */
	return 1;
}

/* Gives every piece in [start, end) the protection target: the pieces whose state changes are added or removed. */
static void
model_protect(
	struct model *model,
	uint64_t start,
	uint64_t end,
	unsigned target)
{
	struct vm_pt_edge prev;
	struct vm_pt_edge next;
	uint64_t amount;
	unsigned i;

	/* Makes the range start and end at region boundaries. */
	if (model_split_at(model, start) == 0)
		return;
	if (model_split_at(model, end) == 0)
		return;

	/* Changes the pieces in order, each with the neighbours of that moment. */
	for (i = 0;
	     i < model->count;
	     i++) {
		if (model->region[i].start < start || model->region[i].end > end)
			continue;
		if (model->region[i].target == target)
			continue;

		/* A piece that gets a protection pays for the tables the others do not hold. */
		if (target != 0) {
			model_find_edges(model, model->region[i].start, model->region[i].end, &prev, &next);
			model->tables += vm_pt_add_delta(&prev, model->region[i].start, model->region[i].end, &next, &model->shape);
			model->region[i].target = 1;
			continue;
		}

		/* A piece that loses its protection frees the tables only it used. */
		model->region[i].target = 0;
		model_find_edges(model, model->region[i].start, model->region[i].end, &prev, &next);
		amount = vm_pt_remove_delta(&prev, model->region[i].start, model->region[i].end, &next, &model->shape);
		if (amount > model->tables) {
			printf("FAIL model: protect freed %llu of %llu tables\n", (unsigned long long)amount, (unsigned long long)model->tables);
			failures++;
			model->tables = 0;
		} else {
			model->tables -= amount;
		}
	}
}

/* Joins neighbouring regions that touch and have the same protection; the tables do not change. */
static void
model_merge(
	struct model *model)
{
	unsigned i;

	/* Looks at each pair of neighbours. */
	i = 0;
	while (i + 1 < model->count) {
		if (model->region[i].end == model->region[i + 1].start &&
		    model->region[i].target == model->region[i + 1].target) {
			model->region[i].end = model->region[i + 1].end;
			memmove(&model->region[i + 1], &model->region[i + 2], (model->count - i - 2) * sizeof(model->region[0]));
			model->count--;
			continue;
		}
		i++;
	}
}

/* Grows or shrinks the region at index by pages at its end, as brk does. */
static void
model_brk(
	struct model *model,
	unsigned index,
	uint64_t pages,
	unsigned grow)
{
	struct vm_pt_edge prev;
	struct vm_pt_edge next;
	uint64_t old_end;
	uint64_t new_end;
	uint64_t amount;

	/* Takes the region's end. */
	if (index >= model->count)
		return;
	old_end = model->region[index].end;

	/* Growing adds the bytes above the end, next to the region itself. */
	if (grow != 0) {
		new_end = old_end + pages * PAGE;
		if (index + 1 < model->count && model->region[index + 1].start < new_end)
			return;
		if (new_end > model->universe_pages * PAGE)
			return;
		if (model->region[index].target != 0) {
			model_find_edges(model, old_end, new_end, &prev, &next);
			model->tables += vm_pt_add_delta(&prev, old_end, new_end, &next, &model->shape);
		}
		model->region[index].end = new_end;
		return;
	}

	/* Shrinking leaves at least one page and frees the bytes above the new end. */
	if (old_end - model->region[index].start <= pages * PAGE)
		return;
	new_end = old_end - pages * PAGE;
	model->region[index].end = new_end;
	if (model->region[index].target != 0) {
		model_find_edges(model, new_end, old_end, &prev, &next);
		amount = vm_pt_remove_delta(&prev, new_end, old_end, &next, &model->shape);
		if (amount > model->tables) {
			printf("FAIL model: brk freed %llu of %llu tables\n", (unsigned long long)amount, (unsigned long long)model->tables);
			failures++;
			model->tables = 0;
		} else {
			model->tables -= amount;
		}
	}
}

/* Builds a copy of the model by adding its regions in order, as fork does, and tells whether it counts the same tables. */
static int
model_fork_matches(
	const struct model *model)
{
	struct model child;
	unsigned long saved_inserts;
	unsigned long saved_shared;
	unsigned long saved_free;
	uint64_t saved_max;
	unsigned i;

	/* Adds every region that holds mappings to an empty space; the copy does not count in the statistics. */
	saved_inserts = stat_inserts;
	saved_shared = stat_shared;
	saved_free = stat_free;
	saved_max = stat_max_tables;
	model_init(&child, model->small);
	for (i = 0;
	     i < model->count;
	     i++) {
		if (model->region[i].target == 0)
			continue;
		if (model_insert(&child, model->region[i].start, model->region[i].end, 1) == 0)
			return 0;
	}

	/* Puts the statistics back as they were before the copy. */
	stat_inserts = saved_inserts;
	stat_shared = saved_shared;
	stat_free = saved_free;
	stat_max_tables = saved_max;

	/* Succeeded: the child counts what the parent counts. */
	return child.tables == model->tables;
}

/* Counts the tables from scratch by sweeping the regions in order and counting each block once. */
static uint64_t
model_sweep_tables(
	const struct model *model)
{
	unsigned level;
	unsigned i;
	unsigned counted_any;
	uint64_t counted_last;
	uint64_t first_block;
	uint64_t last_block;
	uint64_t total;

	/* Counts level by level. */
	total = 0;
	for (level = 0;
	     level < model->shape.levels;
	     level++) {
		counted_any = 0;
		counted_last = 0;
		for (i = 0;
		     i < model->count;
		     i++) {
			if (model->region[i].target == 0)
				continue;
			first_block = model->region[i].start >> model->shape.shift[level];
			last_block = (model->region[i].end - 1) >> model->shape.shift[level];

			/* A block that the previous region already counted is skipped. */
			if (counted_any != 0 && first_block <= counted_last)
				first_block = counted_last + 1;
			if (first_block <= last_block) {
				total += last_block - first_block + 1;
				counted_any = 1;
				counted_last = last_block;
			}
		}
	}

	/* Succeeded: the tables. */
	return total;
}

/* Counts the tables of the small geometry by marking the block of every mapped page. */
static uint64_t
model_brute_tables(
	const struct model *model)
{
	unsigned char seen[VM_PT_LEVELS_MAX][SMALL_PAGES];
	unsigned level;
	unsigned i;
	uint64_t page;
	uint64_t total;

	/* Marks the block of each page of each region that holds mappings. */
	memset(seen, 0, sizeof(seen));
	for (i = 0;
	     i < model->count;
	     i++) {
		if (model->region[i].target == 0)
			continue;
		for (page = model->region[i].start / PAGE;
		     page < model->region[i].end / PAGE;
		     page++) {
			for (level = 0;
			     level < model->shape.levels;
			     level++)
				seen[level][(page * PAGE) >> model->shape.shift[level]] = 1;
		}
	}

	/* Counts the marked blocks. */
	total = 0;
	for (level = 0;
	     level < model->shape.levels;
	     level++) {
		for (page = 0;
		     page < SMALL_PAGES;
		     page++)
			total += seen[level][page];
	}

	/* Succeeded: the tables. */
	return total;
}

/* Picks a page-aligned range at random, often near a block boundary so that tables are shared. */
static void
model_random_range(
	struct model *model,
	uint64_t *start,
	uint64_t *end)
{
	static const uint64_t units[6] = {PAGE, MIB2, GIB1, GIB512, MIB2, GIB1};
	uint64_t base;
	uint64_t offset;
	uint64_t length;
	uint64_t limit;
	uint64_t choice;

	/* The small geometry is a flat run of pages. */
	if (model->small != 0) {
		base = random_below(SMALL_PAGES - 1);
		if (random_below(4) == 0)
			length = 1 + random_below(300);
		else
			length = 1 + random_below(40);
		if (base + length > SMALL_PAGES)
			length = SMALL_PAGES - base;
		*start = base * PAGE;
		*end = (base + length) * PAGE;
		return;
	}

	/* The real geometry starts near a multiple of a block size, a few pages either way. */
	base = units[random_below(6)] * random_below(4);
	offset = random_below(33) * PAGE;
	if (base >= 16 * PAGE)
		base -= 16 * PAGE;
	base += offset;

	/* A length of mostly a few pages, sometimes some thousands, rarely more than a block. */
	choice = random_below(20);
	if (choice < 12)
		length = 1 + random_below(16);
	else if (choice < 18)
		length = 1 + random_below(2048);
	else if (choice < 19)
		length = 1 + random_below(1048576);
	else
		length = 1 + random_below(512ULL * 512ULL * 2ULL);
	limit = model->universe_pages - (base / PAGE);
	if (length > limit)
		length = limit;
	*start = base;
	*end = base + length * PAGE;
}

/* Compares the model's count with the counts made from scratch; true when they agree. */
static int
model_verify(
	const struct model *model,
	uint64_t seed,
	unsigned long step,
	const char *op)
{
	uint64_t sweep;
	uint64_t brute;

	/* The sweep count is the reference for both geometries. */
	checks++;
	sweep = model_sweep_tables(model);
	if (sweep != model->tables) {
		printf("FAIL property %s (seed %llu step %lu): accounted %llu sweep %llu\n", op, (unsigned long long)seed, step, (unsigned long long)model->tables, (unsigned long long)sweep);
		failures++;
		return 0;
	}

	/* The small geometry is also counted page by page, which checks the sweep itself. */
	if (model->small != 0) {
		checks++;
		brute = model_brute_tables(model);
		if (brute != model->tables) {
			printf("FAIL property %s (seed %llu step %lu): accounted %llu pages %llu\n", op, (unsigned long long)seed, step, (unsigned long long)model->tables, (unsigned long long)brute);
			failures++;
			return 0;
		}
	}

	/* A fork that adds the regions in order counts the same. */
	checks++;
	if (model_fork_matches(model) == 0) {
		printf("FAIL property fork after %s (seed %llu step %lu)\n", op, (unsigned long long)seed, step);
		failures++;
		return 0;
	}

	/* Succeeded: every count agrees. */
	return 1;
}

/* Runs the random sequence of address space operations and checks the count after each. */
static void
test_property(
	uint64_t seed,
	unsigned long steps,
	unsigned small)
{
	struct model model;
	uint64_t start;
	uint64_t end;
	unsigned long step;
	unsigned target;
	unsigned choice;
	unsigned index;
	const char *op;

	/* Starts from an empty address space and the given seed. */
	random_state = seed != 0 ? seed : 1;
	model_init(&model, small);
	printf("property: %s geometry, seed %llu, %lu steps\n", small != 0 ? "small" : "x86_64", (unsigned long long)seed, steps);

	/* Applies one random operation at a time. */
	for (step = 0;
	     step < steps;
	     step++) {
		choice = (unsigned)random_below(100);
		op = "none";
		model_random_range(&model, &start, &end);
		target = random_below(5) != 0 ? 1U : 0U;
		if (choice < 30) {
			op = "map";
			(void)model_insert(&model, start, end, target);
		} else if (choice < 50) {
			op = "unmap";
			model_unmap(&model, start, end);
		} else if (choice < 62) {
			op = "map-fixed";
			model_unmap(&model, start, end);
			(void)model_insert(&model, start, end, target);
		} else if (choice < 78) {
			op = "mprotect";
			model_protect(&model, start, end, target);
		} else if (choice < 88) {
			op = "brk";
			if (model.count != 0) {
				index = (unsigned)random_below(model.count);
				model_brk(&model, index, 1 + random_below(small != 0 ? 20 : 3000), (unsigned)random_below(2));
			}
		} else if (choice < 94) {
			op = "split";
			(void)model_split_at(&model, start);
		} else {
			op = "merge";
			model_merge(&model);
		}

		/* A failure stops the run, with the seed and step in the message. */
		if (model_verify(&model, seed, step, op) == 0)
			return;
	}

	/* Reports what the run met. */
	printf("property: %lu inserts, %lu removes, %lu with a shared table, %lu costing nothing, up to %llu tables\n", stat_inserts, stat_removes, stat_shared, stat_free, (unsigned long long)stat_max_tables);
	stat_inserts = 0;
	stat_removes = 0;
	stat_shared = 0;
	stat_free = 0;
	stat_max_tables = 0;

	/* Every region taken out leaves no table behind. */
	model_unmap(&model, 0, model.universe_pages * PAGE);
	check_u64("property empty at end", model.tables, 0);
}

/* Runs every check; the optional arguments are the seed and the number of steps of the property run. */
int
main(
	int argc,
	char **argv)
{
	uint64_t seed;
	unsigned long steps;

	/* Takes the seed and the step count of the property run. */
	seed = DEFAULT_SEED;
	steps = DEFAULT_STEPS;
	if (argc > 1)
		seed = strtoull(argv[1], NULL, 0);
	if (argc > 2)
		steps = strtoul(argv[2], NULL, 0);
	printf("sizeof(size_t) = %u\n", (unsigned)sizeof(size_t));

	/* Runs the fixed cases. */
	test_shapes();
	test_tables_for_range();
	test_add_delta();
	test_remove_delta();
	test_pt_pages_and_target();
	test_window();
	test_meta();
	test_region();
	test_pin();
	test_exec();
	test_kmalloc();
	test_limits();
	test_check();
	test_saturation();

	/* Runs the property sequence on the small geometry (counted page by page) and on the real one. */
	test_property(seed, steps, 1);
	test_property(seed + 1, steps, 0);

	/* Reports the outcome. */
	printf("%lu checks, %u failed\n", checks, failures);
	if (failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}
