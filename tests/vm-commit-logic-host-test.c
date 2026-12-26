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

#include <uapi/errno.h>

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
static void test_kernel_share(void);
static void test_saturation(void);
static void test_floors(void);
static void test_arena(void);
static void test_token(void);
static void test_phys(void);
static void test_phys_torn(void);
static void test_shortage(void);
static void test_transient(void);
static void test_fork_prealloc(void);
static void test_pinned(void);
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

/* Checks the book and pages of a kern_malloc of the page path: a block of an arena is free, any other is charged by its pages. */
static void
test_kmalloc(void)
{
	struct vm_kmalloc_charge charge;

	/* A block taken from an arena is not charged, whatever its size. */
	charge = vm_kmalloc_charge_pages(PAGE - 64, 64, 1);
	check_u64("arena small kind", charge.kind, VM_KMALLOC_CHARGE_ARENA);
	check_u64("arena small pages", charge.pages, 0);
	charge = vm_kmalloc_charge_pages(0, 64, 1);
	check_u64("arena zero kind", charge.kind, VM_KMALLOC_CHARGE_ARENA);
	check_u64("arena zero pages", charge.pages, 0);

	/* A large block of the arena (several pages, no limit of one page) is free too. */
	charge = vm_kmalloc_charge_pages(5 * PAGE, 64, 1);
	check_u64("arena big kind", charge.kind, VM_KMALLOC_CHARGE_ARENA);
	check_u64("arena big pages", charge.pages, 0);
	charge = vm_kmalloc_charge_pages(UINT64_MAX, 64, 1);
	check_u64("arena max kind", charge.kind, VM_KMALLOC_CHARGE_ARENA);
	check_u64("arena max pages", charge.pages, 0);

	/* A block not from an arena is charged to the kernel for the pages it spans, at the page boundary. */
	charge = vm_kmalloc_charge_pages(PAGE - 64, 64, 0);
	check_u64("plain exact kind", charge.kind, VM_KMALLOC_CHARGE_KERNEL);
	check_u64("plain exact pages", charge.pages, 1);
	charge = vm_kmalloc_charge_pages(PAGE - 63, 64, 0);
	check_u64("plain over pages", charge.pages, 2);
	charge = vm_kmalloc_charge_pages(PAGE - 65, 64, 0);
	check_u64("plain under pages", charge.pages, 1);
	charge = vm_kmalloc_charge_pages(0, 64, 0);
	check_u64("plain zero pages", charge.pages, 1);
	charge = vm_kmalloc_charge_pages(2 * PAGE - 64, 64, 0);
	check_u64("two pages exact", charge.pages, 2);
	charge = vm_kmalloc_charge_pages(2 * PAGE - 63, 64, 0);
	check_u64("two pages plus one", charge.pages, 3);
	charge = vm_kmalloc_charge_pages(2 * PAGE - 65, 64, 0);
	check_u64("two pages minus one", charge.pages, 2);
	charge = vm_kmalloc_charge_pages(5 * PAGE, 64, 0);
	check_u64("big kind", charge.kind, VM_KMALLOC_CHARGE_KERNEL);
	check_u64("big pages", charge.pages, 6);

	/* A size at the end of the 64-bit space does not wrap to a small charge. */
	charge = vm_kmalloc_charge_pages(UINT64_MAX, 64, 0);
	check_u64("max size kind", charge.kind, VM_KMALLOC_CHARGE_KERNEL);
	check_u64("max size pages", charge.pages, (UINT64_MAX / PAGE) + 1);
	charge = vm_kmalloc_charge_pages(UINT64_MAX - 63, 64, 0);
	check_u64("max exact pages", charge.pages, (UINT64_MAX / PAGE) + 1);
	charge = vm_kmalloc_charge_pages(UINT64_MAX - 64, 64, 0);
	check_u64("max minus one pages", charge.pages, (UINT64_MAX / PAGE) + 1);
}

/*
 * Checks the kernel's share: a user's anonymous memory and large pins stop
 * short of it, small pins and the superuser do not, and on small machines,
 * with and without swap, the lines stay in order and above zero.
 */
static void
test_kernel_share(void)
{
	static const uint64_t ram[5] = { 65536, 131072, 524288, 2097152, 8388608 };
	static const uint64_t swap[2] = { 0, 262144 };
	struct vm_commit_limits limits;
	uint64_t line;
	uint64_t share;
	uint64_t eighth;
	uint64_t least;
	unsigned refused;
	unsigned machine;
	unsigned disk;

	/* 2 GiB without swap: T 520959, 16384 for the superuser and 8192 of the share. */
	limits = vm_commit_limits_from_reserve(524288, 3329, 0, 524288);
	line = 520959 - 16384 - 8192;
	check_u64("share t", limits.t_limit, 520959);
	check_u64("share size", limits.kernel_share, 8192);

	/* The line of a user's anonymous memory. */
	check_u64("share user anon to line", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, line, 0, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("share user anon past line", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, line + 1, 0, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("share user anon past line refused", refused, 1);
	check_u64("share priv anon past line", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, line + 1, 0, 0, &refused), VM_COMMIT_CHECK_OK);

	/* A pin of up to 17 pages, a request of 64 KiB with its header, takes from the share, a larger one does not. */
	check_u64("share of 0 pages", vm_commit_pin_share(&limits, 0), 0);
	check_u64("share of 17 pages", vm_commit_pin_share(&limits, 17), 0);
	check_u64("share of 18 pages", vm_commit_pin_share(&limits, 18), 8192);
	check_u64("share of a 64 KiB request", vm_commit_pin_share(&limits, vm_kmalloc_charge_pages(65536, 64, 0).pages), 0);
	check_u64("share small pin", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, line, 0, 0, 17, vm_commit_pin_share(&limits, 17), &refused), VM_COMMIT_CHECK_OK);
	check_u64("share large pin", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, line, 0, 0, 18, vm_commit_pin_share(&limits, 18), &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("share large pin refused", refused, 1);
	check_u64("share priv small pin", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, line, 0, 0, 16, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("share priv large pin", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, line, 0, 0, 18, 0, &refused), VM_COMMIT_CHECK_OK);

	/* A large pin that leaves the whole share free is accepted: it is held where user memory is. */
	check_u64("share large pin below line", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, line - 18, 0, 0, 18, vm_commit_pin_share(&limits, 18), &refused), VM_COMMIT_CHECK_OK);

	/* The small pins end where the superuser's share begins. */
	check_u64("share used by small pins", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, line, 8192 - 16, 0, 16, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("share spent", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, line, 8192, 0, 1, 0, &refused), VM_COMMIT_CHECK_OVER_T);

	/* What a user is shown as left is the line of a user's memory. */
	check_u64("share user available", vm_commit_available_pages(limits.t_limit, limits.root_t + limits.kernel_share, 0, 0), line);

	/* A swap removal is judged by all of T, not by a user's line. */
	check_true("share swap removal", vm_commit_total_fits(limits.t_limit - 100, 100, limits.t_limit) == 1);

	/* Small and large machines, with and without swap: the lines stay in order and above zero. */
	for (machine = 0; machine < 5; machine++) {
		for (disk = 0; disk < 2; disk++) {
			limits = vm_commit_limits_from_reserve(ram[machine] - ram[machine] / 8, ram[machine] / 64, swap[disk], ram[machine]);
			share = limits.kernel_share;
			eighth = limits.t_limit / 8;
			least = 4096;
			if (eighth < least)
				least = eighth;
			check_true("share at least 16 MiB or an eighth", share >= least);
			check_true("share at most 64 MiB", share <= 16384);
			check_true("share at most an eighth", share <= eighth);
			check_true("share leaves users memory", limits.root_t + share < limits.t_limit);

			/* The line of a user's memory is positive and below the line of small pins. */
			line = limits.t_limit - limits.root_t - share;
			check_u64("share line ok", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, line, 0, 0, &refused), VM_COMMIT_CHECK_OK);
			check_u64("share line over", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, line + 1, 0, 0, &refused), VM_COMMIT_CHECK_OVER_T);
			check_u64("share small pin ok", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, line, 0, 0, 1, 0, &refused), VM_COMMIT_CHECK_OK);
		}
	}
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
	check_u64("8G share", limits.kernel_share, 16384);
	check_u64("8G root p", limits.root_p, 16384);

	/* 2 GiB, 3329 pages: Wmin is a sixteenth, 128 MiB; root 64 MiB and 16 MiB. */
	limits = vm_commit_limits_from_reserve(524288, 3329, 0, 524288);
	check_u64("2G t", limits.t_limit, 524288 - 3329);
	check_u64("2G wmin", limits.wmin, 32768);
	check_u64("2G p", limits.p_limit, 524288 - 3329 - 32768);
	check_u64("2G root t", limits.root_t, 16384);
	check_u64("2G share", limits.kernel_share, 8192);
	check_u64("2G root p", limits.root_p, 4096);

	/* 512 MiB, 737 pages: Wmin is the floor of 32 MiB, which a sixteenth equals; root is the floor too. */
	limits = vm_commit_limits_from_reserve(131072, 737, 0, 131072);
	check_u64("512M t", limits.t_limit, 131072 - 737);
	check_u64("512M wmin", limits.wmin, 8192);
	check_u64("512M p", limits.p_limit, 131072 - 737 - 8192);
	check_u64("512M root t", limits.root_t, 8192);
	check_u64("512M share", limits.kernel_share, 4096);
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
	check_u64("small share", limits.kernel_share, 19263 / 8);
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
	check_u64("no ram share", limits.kernel_share, 0);
	check_u64("no ram root p", limits.root_p, 0);

	/* A swap can lift T above an R0 that is under the reserve. */
	limits = vm_commit_limits_from_reserve(100, 737, 1000, 100);
	check_u64("swap over small t", limits.t_limit, 363);
	check_u64("swap over small share", limits.kernel_share, 363 / 8);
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
	limits.kernel_share = 0;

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
	check_u64("user anon 900", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 900, 0, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("user anon 900 refused", refused, 0);
	check_u64("user anon 901", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 901, 0, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("user anon 901 refused", refused, 1);

	/* A request past T itself is refused for the superuser too, so the reserve is not the reason. */
	check_u64("user anon 1001", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 1001, 0, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("user anon 1001 refused", refused, 0);

	/* The superuser may reserve up to T. */
	check_u64("priv anon 1000", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 1000, 0, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("priv anon 1000 refused", refused, 0);
	check_u64("priv anon 1001", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 1001, 0, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("priv anon 901", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 901, 0, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("priv anon 901 refused", refused, 0);

	/* The total counts the anonymous reservation and the pinned book. */
	check_u64("user total 900", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 500, 300, 100, 0, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("user total 901", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 500, 300, 101, 0, 0, &refused), VM_COMMIT_CHECK_OVER_T);

	/* An ordinary user may pin up to P less the reserve. */
	check_u64("user pin 550", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 0, 550, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("user pin 551", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 0, 551, 0, &refused), VM_COMMIT_CHECK_OVER_P);
	check_u64("user pin 551 refused", refused, 1);

	/* The superuser may pin up to P and no more. */
	check_u64("priv pin 600", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 0, 600, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("priv pin 601", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 0, 601, 0, &refused), VM_COMMIT_CHECK_OVER_P);
	check_u64("priv pin 551", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 0, 551, 0, &refused), VM_COMMIT_CHECK_OK);

	/* A pin counts what is already pinned. */
	check_u64("user pin after pinned", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 500, 0, 50, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("user pin after pinned over", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 500, 0, 51, 0, &refused), VM_COMMIT_CHECK_OVER_P);

	/* T is asked before P when both are over. */
	check_u64("both over", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 500, 100, 0, 550, 0, &refused), VM_COMMIT_CHECK_OVER_T);

	/* A request that pins nothing is not refused for P, even when pinned already passed what a user may pin. */
	check_u64("anon after the reserve was used by priv", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 580, 10, 0, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("anon after pinned over p", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 700, 10, 0, 0, &refused), VM_COMMIT_CHECK_OK);

	/* A request for nothing is allowed even when the books are full. */
	check_u64("nothing at full", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 1000, 0, 0, 0, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("nothing at full refused", refused, 0);

	/* The refusal flag may be left out. */
	check_u64("no flag", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 901, 0, 0, NULL), VM_COMMIT_CHECK_OVER_T);

	/* Counts that do not fit stop at the maximum and are refused. */
	check_u64("add max anon", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, UINT64_MAX, 0, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("anon max plus one", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, UINT64_MAX, 0, 1, 0, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("pinned max plus one", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, UINT64_MAX, 0, 1, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("anon pinned sum wraps", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, UINT64_MAX / 2 + 1, UINT64_MAX / 2 + 1, 1, 0, 0, &refused), VM_COMMIT_CHECK_OVER_T);

	/* A reserve larger than the limit leaves a user nothing. */
	limits.root_t = 2000;
	check_u64("reserve over limit", vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &limits, 0, 0, 1, 0, 0, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("reserve over limit, priv", vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &limits, 0, 0, 1, 0, 0, &refused), VM_COMMIT_CHECK_OK);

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

/* Builds the floor input of a machine by hand from the numbers of the design, without the helper that the code offers. */
static struct vm_floor_input
floor_input_by_hand(
	uint64_t token_f,
	uint64_t token_w,
	uint64_t cpus,
	uint64_t free_min_old)
{
	struct vm_floor_input input;

	/* F: no large slot, 16 small pages, 51 below the floor.  W: one large slot, 16 small, 52.  WJ: two large, 32 small, 51.  WF (one in the system): two large, 16 small, 51.  A block of the arena is at most 17 pages. */
	input.token_f = token_f;
	input.token_w = token_w;
	input.token_wf = 1;
	input.cpus = cpus;
	input.free_min_old = free_min_old;
	input.smax_pages = 17;
	input.shape_f.large_slots = 0;
	input.shape_f.small_pages = 16;
	input.shape_f.budget = 51;
	input.shape_w.large_slots = 1;
	input.shape_w.small_pages = 16;
	input.shape_w.budget = 52;
	input.shape_wj.large_slots = 2;
	input.shape_wj.small_pages = 32;
	input.shape_wj.budget = 51;
	input.shape_wf.large_slots = 2;
	input.shape_wf.small_pages = 16;
	input.shape_wf.budget = 51;

	/* Succeeded: the input. */
	return input;
}

/* Checks one machine of the table of the design against the floors. */
static void
check_machine(
	const char *name,
	const struct vm_floors *floors,
	uint64_t rline,
	uint64_t rhal0,
	uint64_t lk,
	uint64_t delta_k,
	uint64_t lf,
	uint64_t rres,
	uint64_t arena)
{
	char what[64];

	/* Compares each column of the row. */
	snprintf(what, sizeof(what), "%s rline", name);
	check_u64(what, floors->rline, rline);
	snprintf(what, sizeof(what), "%s rhal0", name);
	check_u64(what, floors->rhal0, rhal0);
	snprintf(what, sizeof(what), "%s lk", name);
	check_u64(what, floors->lk, lk);
	snprintf(what, sizeof(what), "%s delta_k", name);
	check_u64(what, floors->delta_k, delta_k);
	snprintf(what, sizeof(what), "%s lf", name);
	check_u64(what, floors->lf, lf);
	snprintf(what, sizeof(what), "%s rres", name);
	check_u64(what, floors->rres, rres);
	snprintf(what, sizeof(what), "%s arena", name);
	check_u64(what, floors->arena_pages, arena);
}

/* Checks Rline, Lk, the gap, Lf, Rres and the arena of the three machines of the table, and the edges of the formulas. */
static void
test_floors(void)
{
	struct vm_floor_input input;
	struct vm_floors floors;
	struct vm_io_token_counts counts;

	/* 8 GiB, 8 CPUs: 18 F tokens, 4 W and the WF; Rline 18*51 + 3*52 + 51 + 51 = 1176; Lk 1240, gap 620, Lk + gap 1860 under the old free_min, a 512th of 2097152 pages = 4096. */
	input = floor_input_by_hand(18, 4, 8, 4096);
	floors = vm_commit_limits_compute(&input);
	check_machine("8G", &floors, 1176, 64, 1240, 620, 4096, 4161, 18 * 16 + 3 * 33 + 66 + 50);
	check_u64("8G arena 503", floors.arena_pages, 503);

	/* The helper gives the same input from the CPUs and the RAM. */
	input = vm_floor_input_for(8, 2097152, 0);
	floors = vm_commit_limits_compute(&input);
	check_machine("8G helper", &floors, 1176, 64, 1240, 620, 4096, 4161, 503);

	/* 2 GiB, 16 CPUs: 34 F tokens; Rline 34*51 + 156 + 51 + 51 = 1992; Lk 2120; the gap 1060; Lf is Lk + gap = 3180 (above the old 1024); Rres 3180 + 128 + 1. */
	input = floor_input_by_hand(34, 4, 16, 1024);
	floors = vm_commit_limits_compute(&input);
	check_machine("2G", &floors, 1992, 128, 2120, 1060, 3180, 3309, 34 * 16 + 3 * 33 + 66 + 50);
	check_u64("2G arena 759", floors.arena_pages, 759);
	input = vm_floor_input_for(16, 524288, 0);
	floors = vm_commit_limits_compute(&input);
	check_machine("2G helper", &floors, 1992, 128, 2120, 1060, 3180, 3309, 759);

	/* 512 MiB, 4 CPUs, small memory: 2 F and 3 W tokens; Rline 2*51 + 2*52 + 51 + 51 = 308; Lk 340; the gap is the 256 floor (half of Lk is 170); Lf 596 above the old 256; Rres 596 + 32 + 1. */
	input = floor_input_by_hand(2, 3, 4, 256);
	floors = vm_commit_limits_compute(&input);
	check_machine("512M", &floors, 308, 32, 340, 256, 596, 629, 2 * 16 + 2 * 33 + 66 + 50);
	check_u64("512M arena 214", floors.arena_pages, 214);
	input = vm_floor_input_for(4, 131072, 1);
	floors = vm_commit_limits_compute(&input);
	check_machine("512M helper", &floors, 308, 32, 340, 256, 596, 629, 214);

	/* The small-memory build keeps 2 and 3 tokens whatever the CPUs. */
	counts = vm_io_token_counts_for(64, 1);
	check_u64("small f", counts.f, 2);
	check_u64("small w", counts.w, 3);
	check_u64("small wf", counts.wf, 1);
	counts = vm_io_token_counts_for(8, 0);
	check_u64("8 cpu f", counts.f, 18);
	check_u64("8 cpu w", counts.w, 4);
	check_u64("8 cpu wf", counts.wf, 1);
	counts = vm_io_token_counts_for(0, 0);
	check_u64("0 cpu f", counts.f, 2);
	counts = vm_io_token_counts_for(UINT64_MAX, 0);
	check_u64("max cpu f", counts.f, UINT64_MAX);
	check_u64("max cpu wf", counts.wf, 1);

	/* The old free_min: a 512th of the RAM, at least 256 pages, with the edge at 131072 pages. */
	check_u64("free_min 8G", vm_free_min_old(2097152), 4096);
	check_u64("free_min 2G", vm_free_min_old(524288), 1024);
	check_u64("free_min 512M", vm_free_min_old(131072), 256);
	check_u64("free_min just above", vm_free_min_old(131072 + 512), 257);
	check_u64("free_min just below", vm_free_min_old(131072 - 1), 256);
	check_u64("free_min tiny", vm_free_min_old(0), 256);

	/* The gap is half of Lk, but never under 256: Lk 511 and 512 and 513 give 256, 514 gives 257.  One W token (the journal's) with the budget set to Lk and no HAL pages. */
	input = floor_input_by_hand(0, 1, 0, 0);
	input.token_wf = 0;
	input.shape_wj.budget = 511;
	floors = vm_commit_limits_compute(&input);
	check_u64("gap lk 511", floors.delta_k, 256);
	check_u64("lk 511", floors.lk, 511);
	check_u64("no wf arena", floors.arena_pages, 66);
	check_u64("no wf rline", floors.rline, 511);
	input.token_wf = 2;
	floors = vm_commit_limits_compute(&input);
	check_u64("two wf arena", floors.arena_pages, 66 + 100);
	check_u64("two wf rline", floors.rline, 511 + 102);
	input.token_wf = 0;
	input.shape_wj.budget = 512;
	floors = vm_commit_limits_compute(&input);
	check_u64("gap lk 512", floors.delta_k, 256);
	input.shape_wj.budget = 513;
	floors = vm_commit_limits_compute(&input);
	check_u64("gap lk 513", floors.delta_k, 256);
	input.shape_wj.budget = 514;
	floors = vm_commit_limits_compute(&input);
	check_u64("gap lk 514", floors.delta_k, 257);
	check_u64("lf lk 514 old 0", floors.lf, 514 + 257);
	input.shape_wj.budget = 100;
	floors = vm_commit_limits_compute(&input);
	check_u64("gap lk 100", floors.delta_k, 256);
	check_u64("lf lk 100", floors.lf, 356);

	/* Lf is the larger of the old free_min and Lk + gap (771 here), with the edge at the tie. */
	input.shape_wj.budget = 514;
	input.free_min_old = 770;
	floors = vm_commit_limits_compute(&input);
	check_u64("lf old 770", floors.lf, 771);
	input.free_min_old = 771;
	floors = vm_commit_limits_compute(&input);
	check_u64("lf old 771", floors.lf, 771);
	input.free_min_old = 772;
	floors = vm_commit_limits_compute(&input);
	check_u64("lf old 772", floors.lf, 772);
	check_u64("rres old 772", floors.rres, 772 + 0 + 1);

	/* Each term of Rline and of the reserve moves its own result. */
	input = floor_input_by_hand(18, 4, 8, 4096);
	input.cpus = 9;
	floors = vm_commit_limits_compute(&input);
	check_u64("cpu rhal0", floors.rhal0, 72);
	check_u64("cpu lk", floors.lk, 1176 + 72);
	check_u64("cpu rres", floors.rres, 4096 + 72 + 1);
	input = floor_input_by_hand(19, 4, 8, 4096);
	floors = vm_commit_limits_compute(&input);
	check_u64("one more f rline", floors.rline, 1176 + 51);
	check_u64("one more f arena", floors.arena_pages, 503 + 16);
	input = floor_input_by_hand(18, 5, 8, 4096);
	floors = vm_commit_limits_compute(&input);
	check_u64("one more w rline", floors.rline, 1176 + 52);
	check_u64("one more w arena", floors.arena_pages, 503 + 33);
	input = floor_input_by_hand(18, 4, 8, 4096);
	input.shape_wj.large_slots = 1;
	floors = vm_commit_limits_compute(&input);
	check_u64("wj one large arena", floors.arena_pages, 503 - 17);
	check_u64("wj one large rline", floors.rline, 1176);

	/* With Lf at the old free_min the reserve counts Lf, not Lk + gap. */
	input = floor_input_by_hand(18, 4, 8, 5000);
	floors = vm_commit_limits_compute(&input);
	check_u64("old larger lf", floors.lf, 5000);
	check_u64("old larger rres", floors.rres, 5000 + 64 + 1);

	/* The most tokens do not wrap; no W token at all does not wrap the count of shared ones. */
	input = floor_input_by_hand(UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX);
	floors = vm_commit_limits_compute(&input);
	check_u64("max rline", floors.rline, UINT64_MAX);
	check_u64("max arena", floors.arena_pages, UINT64_MAX);
	check_u64("max lk", floors.lk, UINT64_MAX);
	check_u64("max rres", floors.rres, UINT64_MAX);
	input = floor_input_by_hand(0, 0, 0, 0);
	floors = vm_commit_limits_compute(&input);
	check_u64("no w rline", floors.rline, 51 + 51);
	check_u64("no w arena", floors.arena_pages, 66 + 50);

	/* The reserve feeds the limits: 8 GiB with Rres 4161 leaves T of 2097152 - 4161 and 64 MiB for root's P. */
	input = vm_floor_input_for(8, 2097152, 0);
	floors = vm_commit_limits_compute(&input);
	check_u64("limits from computed rres t", vm_commit_limits_from_reserve(2097152, floors.rres, 0, 2097152).t_limit, 2097152 - 4161);
}

/* Checks the shapes, the arena layout and the sorting of blocks. */
static void
test_arena(void)
{
	struct vm_io_token_shape shape;
	struct vm_io_token_shape wj;
	uint64_t index;
	uint64_t seen;

	/* F, W, the page-out W and WJ at the sizes of the table. */
	shape = vm_io_token_shape_for(VM_IO_TOKEN_F);
	check_u64("F large", shape.large_slots, 0);
	check_u64("F small", shape.small_pages, 16);
	check_u64("F budget", shape.budget, 51);
	check_u64("F arena", vm_io_arena_pages(&shape, 17), 16);
	shape = vm_io_token_shape_for(VM_IO_TOKEN_W);
	check_u64("W large", shape.large_slots, 1);
	check_u64("W small", shape.small_pages, 16);
	check_u64("W budget", shape.budget, 52);
	check_u64("W arena", vm_io_arena_pages(&shape, 17), 33);
	shape = vm_io_token_shape_for(VM_IO_TOKEN_WF);
	check_u64("WF large", shape.large_slots, 2);
	check_u64("WF small", shape.small_pages, 16);
	check_u64("WF budget", shape.budget, 51);
	check_u64("WF arena", vm_io_arena_pages(&shape, 17), 50);
	check_u64("WF arena with smax 9", vm_io_arena_pages(&shape, 9), 2 * 9 + 16);
	shape = vm_io_token_shape_for(VM_IO_TOKEN_W_PAGEOUT);
	check_u64("W pageout large", shape.large_slots, 1);
	check_u64("W pageout small", shape.small_pages, 16);
	check_u64("W pageout budget", shape.budget, 52);
	wj = vm_io_token_shape_for(VM_IO_TOKEN_WJ);
	check_u64("WJ large", wj.large_slots, 2);
	check_u64("WJ small", wj.small_pages, 32);
	check_u64("WJ budget", wj.budget, 51);
	check_u64("WJ arena", vm_io_arena_pages(&wj, 17), 66);
	check_u64("arena with smax 9", vm_io_arena_pages(&wj, 9), 2 * 9 + 32);
	check_u64("arena max", vm_io_arena_pages(&wj, UINT64_MAX), UINT64_MAX);

	/* A block sorts by its pages with the header: one page is small, 2..17 large, more too big. */
	check_u64("class empty", vm_io_arena_class_for(0, 0, 17), VM_IO_ARENA_SMALL);
	check_u64("class one page", vm_io_arena_class_for(PAGE - 64, 64, 17), VM_IO_ARENA_SMALL);
	check_u64("class one page plus one", vm_io_arena_class_for(PAGE - 63, 64, 17), VM_IO_ARENA_LARGE);
	check_u64("class 17 pages", vm_io_arena_class_for(17 * PAGE - 64, 64, 17), VM_IO_ARENA_LARGE);
	check_u64("class 17 pages plus one", vm_io_arena_class_for(17 * PAGE - 63, 64, 17), VM_IO_ARENA_TOO_BIG);
	check_u64("class 64 KiB block with header", vm_io_arena_class_for(65536, 64, 17), VM_IO_ARENA_LARGE);
	check_u64("class smax 9", vm_io_arena_class_for(9 * PAGE - 64, 64, 9), VM_IO_ARENA_LARGE);
	check_u64("class smax 9 plus one", vm_io_arena_class_for(9 * PAGE - 63, 64, 9), VM_IO_ARENA_TOO_BIG);
	check_u64("class max", vm_io_arena_class_for(UINT64_MAX, 64, 17), VM_IO_ARENA_TOO_BIG);

	/* The layout is the large slots then the small pages: WJ has slots 0, 17 and then pages 34..65. */
	check_u64("slot 0", vm_io_arena_slot_page(&wj, 17, 0), 0);
	check_u64("slot 1", vm_io_arena_slot_page(&wj, 17, 1), 17);
	check_u64("slot 2", vm_io_arena_slot_page(&wj, 17, 2), 34);
	check_u64("slot 3", vm_io_arena_slot_page(&wj, 17, 3), 35);
	check_u64("slot 33", vm_io_arena_slot_page(&wj, 17, 33), 65);
	check_u64("slot 34 does not exist", vm_io_arena_slot_page(&wj, 17, 34), UINT64_MAX);

	/* Every slot covers its own pages and the last ends at the arena's last page. */
	seen = 0;
	for (index = 0;
	     index < 34;
	     index++) {
		uint64_t page;
		uint64_t length;

		page = vm_io_arena_slot_page(&wj, 17, index);
		length = (index < 2) ? 17 : 1;
		check_true("slot inside arena", page + length <= 66);
		if (index > 0) {
			uint64_t before;
			uint64_t before_length;

			before = vm_io_arena_slot_page(&wj, 17, index - 1);
			before_length = (index - 1 < 2) ? 17 : 1;
			check_true("slots do not overlap", before + before_length == page);
		}
		seen += length;
	}
	check_u64("slots cover the arena", seen, 66);
}

/* Checks the life of a token: arena slots, the budget, references, adoption and the draining state. */
static void
test_token(void)
{
	struct vm_io_token_shape wj;
	struct vm_io_token_shape w;
	struct vm_io_token_shape f;
	struct vm_io_token_state token;
	uint64_t slot;
	uint64_t slots[40];
	unsigned index;

	wj = vm_io_token_shape_for(VM_IO_TOKEN_WJ);
	w = vm_io_token_shape_for(VM_IO_TOKEN_W);
	f = vm_io_token_shape_for(VM_IO_TOKEN_F);

	/* A token that nobody holds gives no slot and no budget, and cannot be put or referred to. */
	vm_io_token_init(&token, &wj);
	check_u64("free alloc", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_NOT_HELD);
	check_u64("free charge", vm_io_token_charge(&token, 1), EINVAL);
	check_u64("free put", vm_io_token_put(&token), VM_IO_TOKEN_ERROR);
	check_u64("free ref", vm_io_token_ref(&token), VM_IO_TOKEN_ERROR);
	check_u64("free nest", vm_io_token_nest(&token), -1);
	check_u64("free adopt", vm_io_token_adopt(&token), -1);
	check_u64("free unref", vm_io_token_unref(&token), VM_IO_TOKEN_ERROR);
	check_u64("free unadopt", vm_io_token_unadopt(&token), -1);

	/* A token can be taken once. */
	check_u64("take", vm_io_token_take(&token), 0);
	check_u64("take twice", vm_io_token_take(&token), -1);

	/* The journal's two large slots and 32 small pages are all that it gives. */
	check_u64("large 0", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_OK);
	check_u64("large 0 slot", slot, 0);
	check_u64("large 1", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_OK);
	check_u64("large 1 slot", slot, 1);
	check_u64("large 2 refused", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_NO_SLOT);
	for (index = 0;
	     index < 32;
	     index++) {
		check_u64("small ok", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slots[index]), VM_IO_ALLOC_OK);
		check_u64("small slot", slots[index], 2 + index);
	}
	check_u64("small 33 refused", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_NO_SLOT);
	check_u64("too big", vm_io_token_alloc(&token, VM_IO_ARENA_TOO_BIG, &slot), VM_IO_ALLOC_TOO_BIG);
	check_u64("live 34", token.live, 34);

	/* A freed large slot serves a block of one page when every small page is used, and is a large slot again when that block is given back. */
	check_u64("free large 0", vm_io_token_free_slot(&token, 0), VM_IO_TOKEN_STILL);
	check_u64("small takes the large slot", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("small in large slot number", slot, 0);
	check_u64("large refused while a small block holds it", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_NO_SLOT);
	check_u64("free the small block in the large slot", vm_io_token_free_slot(&token, 0), VM_IO_TOKEN_STILL);
	check_u64("large reused", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_OK);
	check_u64("large reused slot", slot, 0);

	/* A slot freed in the middle of a run is the one given next, and the others stay as they were. */
	check_u64("free small 7", vm_io_token_free_slot(&token, 7), VM_IO_TOKEN_STILL);
	check_u64("free small 11", vm_io_token_free_slot(&token, 11), VM_IO_TOKEN_STILL);
	check_u64("hole first", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("hole first slot", slot, 7);
	check_u64("hole second", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("hole second slot", slot, 11);
	check_u64("hole none", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_NO_SLOT);

	/* A slot freed twice, or one that does not exist, is a mistake. */
	check_u64("free again", vm_io_token_free_slot(&token, 3), VM_IO_TOKEN_STILL);
	check_u64("free twice", vm_io_token_free_slot(&token, 3), VM_IO_TOKEN_ERROR);
	check_u64("free large twice", vm_io_token_free_slot(&token, 1), VM_IO_TOKEN_STILL);
	check_u64("free large again", vm_io_token_free_slot(&token, 1), VM_IO_TOKEN_ERROR);
	check_u64("free no such slot", vm_io_token_free_slot(&token, 34), VM_IO_TOKEN_ERROR);
	check_u64("free huge slot", vm_io_token_free_slot(&token, UINT64_MAX), VM_IO_TOKEN_ERROR);
	check_u64("live after frees", token.live, 32);

	/* The holder puts the token while blocks are alive: it drains, and only the last block frees it. */
	check_u64("put with live", vm_io_token_put(&token), VM_IO_TOKEN_DRAINING);
	check_u64("draining not taken", vm_io_token_take(&token), -1);
	for (index = 0;
	     index < 34;
	     index++) {
		if (index == 1 || index == 3)
			continue;
		if (index == 33) {
			check_u64("last block frees the token", vm_io_token_free_slot(&token, index), VM_IO_TOKEN_FREED);
		} else {
			check_u64("block frees, token drains", vm_io_token_free_slot(&token, index), VM_IO_TOKEN_STILL);
			check_u64("still draining", token.state, VM_IO_TOKEN_STATE_DRAINING);
		}
	}
	check_u64("free after the last block", token.state, VM_IO_TOKEN_STATE_FREE);

	/* The state after the last free is whole: every slot and the budget clear. */
	vm_io_token_init(&token, &wj);
	check_u64("take again", vm_io_token_take(&token), 0);
	check_u64("alloc one", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("charge before put", vm_io_token_charge(&token, 10), 0);
	check_u64("put with one live", vm_io_token_put(&token), VM_IO_TOKEN_DRAINING);
	check_u64("last free frees", vm_io_token_free_slot(&token, slot), VM_IO_TOKEN_FREED);
	check_u64("freed state", token.state, VM_IO_TOKEN_STATE_FREE);
	check_u64("freed budget", token.budget_used, 0);
	check_u64("freed large bits", token.large_used, 0);
	check_u64("freed small bits", token.small_used, 0);
	check_u64("freed live", token.live, 0);
	check_u64("taken after free", vm_io_token_take(&token), 0);
	check_u64("first slot again", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("first slot again number", slot, 2);

	/* A token with nothing alive is freed by its put at once. */
	vm_io_token_init(&token, &w);
	check_u64("empty take", vm_io_token_take(&token), 0);
	check_u64("empty put", vm_io_token_put(&token), VM_IO_TOKEN_FREED);
	check_u64("empty state", token.state, VM_IO_TOKEN_STATE_FREE);

	/* Nested gets: only the outermost put frees the token. */
	check_u64("nest take", vm_io_token_take(&token), 0);
	check_u64("nest 1", vm_io_token_nest(&token), 0);
	check_u64("nest 2", vm_io_token_nest(&token), 0);
	check_u64("inner put 1", vm_io_token_put(&token), VM_IO_TOKEN_STILL);
	check_u64("inner put 2", vm_io_token_put(&token), VM_IO_TOKEN_STILL);
	check_u64("still in use", token.state, VM_IO_TOKEN_STATE_IN_USE);
	check_u64("outer put", vm_io_token_put(&token), VM_IO_TOKEN_FREED);
	check_u64("put again", vm_io_token_put(&token), VM_IO_TOKEN_ERROR);

	/* The budget below the floor: 52 for a write, 51 for a read; one more is refused; uncharge gives back. */
	check_u64("w take", vm_io_token_take(&token), 0);
	check_u64("w charge 52", vm_io_token_charge(&token, 52), 0);
	check_u64("w charge 1 more", vm_io_token_charge(&token, 1), ENOSPC);
	check_u64("w used", token.budget_used, 52);
	check_u64("w uncharge 2", vm_io_token_uncharge(&token, 2), 0);
	check_u64("w charge 2 again", vm_io_token_charge(&token, 2), 0);
	check_u64("w charge 0", vm_io_token_charge(&token, 0), 0);
	check_u64("w uncharge too much", vm_io_token_uncharge(&token, 53), EINVAL);
	check_u64("w uncharge unchanged", token.budget_used, 52);
	check_u64("w uncharge all", vm_io_token_uncharge(&token, 52), 0);
	check_u64("w charge max", vm_io_token_charge(&token, UINT64_MAX), ENOSPC);
	check_u64("w uncharge 1 of none", vm_io_token_uncharge(&token, 1), EINVAL);
	check_u64("w put", vm_io_token_put(&token), VM_IO_TOKEN_FREED);
	vm_io_token_init(&token, &f);
	check_u64("f take", vm_io_token_take(&token), 0);
	check_u64("f charge 51", vm_io_token_charge(&token, 51), 0);
	check_u64("f charge 1 more", vm_io_token_charge(&token, 1), ENOSPC);
	check_u64("f no large slot", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_NO_SLOT);
	check_u64("f small slot", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("f small slot number", slot, 0);

	/* A request's reference: the token put by its holder stays until the request ends, and another thread may adopt it meanwhile. */
	vm_io_token_init(&token, &w);
	check_u64("ref take", vm_io_token_take(&token), 0);
	check_u64("ref", vm_io_token_ref(&token), VM_IO_TOKEN_STILL);
	check_u64("put with ref", vm_io_token_put(&token), VM_IO_TOKEN_DRAINING);
	check_u64("adopt after put", vm_io_token_adopt(&token), 0);
	check_u64("alloc by the borrower", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("free by the borrower", vm_io_token_free_slot(&token, slot), VM_IO_TOKEN_STILL);
	check_u64("still draining with ref", token.state, VM_IO_TOKEN_STATE_DRAINING);
	check_u64("unadopt", vm_io_token_unadopt(&token), 0);
	check_u64("unadopt twice", vm_io_token_unadopt(&token), -1);
	check_u64("last unref frees", vm_io_token_unref(&token), VM_IO_TOKEN_FREED);
	check_u64("unref state", token.state, VM_IO_TOKEN_STATE_FREE);
	check_u64("unref again", vm_io_token_unref(&token), VM_IO_TOKEN_ERROR);

	/* An adopt with no reference is a mistake; a token whose references are not all gone is not freed. */
	check_u64("take for adopt", vm_io_token_take(&token), 0);
	check_u64("adopt without ref", vm_io_token_adopt(&token), -1);
	check_u64("ref a", vm_io_token_ref(&token), VM_IO_TOKEN_STILL);
	check_u64("ref b", vm_io_token_ref(&token), VM_IO_TOKEN_STILL);
	check_u64("put with two refs", vm_io_token_put(&token), VM_IO_TOKEN_DRAINING);
	check_u64("unref a", vm_io_token_unref(&token), VM_IO_TOKEN_STILL);
	check_u64("draining with one ref", token.state, VM_IO_TOKEN_STATE_DRAINING);
	check_u64("unref b", vm_io_token_unref(&token), VM_IO_TOKEN_FREED);

	/* A reference taken while the holder still has the token does not free it when it ends. */
	check_u64("hold take", vm_io_token_take(&token), 0);
	check_u64("hold ref", vm_io_token_ref(&token), VM_IO_TOKEN_STILL);
	check_u64("hold unref", vm_io_token_unref(&token), VM_IO_TOKEN_STILL);
	check_u64("hold still in use", token.state, VM_IO_TOKEN_STATE_IN_USE);
	check_u64("hold put", vm_io_token_put(&token), VM_IO_TOKEN_FREED);

	/* A token with a block and a reference needs both ended. */
	check_u64("both take", vm_io_token_take(&token), 0);
	check_u64("both alloc", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_OK);
	check_u64("both ref", vm_io_token_ref(&token), VM_IO_TOKEN_STILL);
	check_u64("both put", vm_io_token_put(&token), VM_IO_TOKEN_DRAINING);
	check_u64("both free slot", vm_io_token_free_slot(&token, slot), VM_IO_TOKEN_STILL);
	check_u64("both unref", vm_io_token_unref(&token), VM_IO_TOKEN_FREED);

	/* A shape larger than a bitmap holds is cut to 64 slots. */
	{
		struct vm_io_token_shape big;

		big.large_slots = 100;
		big.small_pages = 100;
		big.budget = 5;
		vm_io_token_init(&token, &big);
		check_u64("cut large", token.shape.large_slots, 64);
		check_u64("cut small", token.shape.small_pages, 64);
	}

	/* The lines below the floor are held to Rline, and press when past half. */
	check_true("lines allowed at the edge", vm_line_below_allowed(1100, 0, 25, 1125) == 1);
	check_true("lines refused one over", vm_line_below_allowed(1100, 0, 26, 1125) == 0);
	check_true("lines allowed none at rline", vm_line_below_allowed(1125, 0, 0, 1125) == 1);
	check_true("lines refused wrap", vm_line_below_allowed(UINT64_MAX, 0, 2, 1125) == 0);
	check_true("lines pressure at half", vm_line_below_pressure(562, 1125) == 0);
	check_true("lines pressure past half", vm_line_below_pressure(563, 1125) == 1);
	check_true("lines pressure of none", vm_line_below_pressure(0, 0) == 0);
}

/* Checks the book of the physical floor: claims, settling, the reading made in the middle of other allocations, and the torn pair. */
static void
test_phys(void)
{
	struct vm_phys_book book;
	uint64_t t0;

	/* A claim is counted at once, so the next one sees it. */
	vm_phys_book_init(&book, 1000);
	check_u64("estimate empty", vm_phys_book_estimate(&book), 1000);
	vm_phys_book_claim(&book, 100);
	check_u64("estimate claimed", vm_phys_book_estimate(&book), 900);
	check_true("enough at the floor", vm_phys_book_enough(&book, 900) == 1);
	check_true("not enough one over", vm_phys_book_enough(&book, 901) == 0);
	vm_phys_book_claim(&book, 100);
	check_u64("estimate two claims", vm_phys_book_estimate(&book), 800);

	/* Settling moves a claim to taken; the estimate does not move. */
	vm_phys_book_settle(&book, 100);
	check_u64("estimate settled", vm_phys_book_estimate(&book), 800);
	check_u64("taken", book.taken, 100);
	check_u64("inflight", book.inflight, 100);

	/* Cancelling returns a claim. */
	vm_phys_book_cancel(&book, 100);
	check_u64("estimate cancelled", vm_phys_book_estimate(&book), 900);
	check_u64("taken after cancel", book.taken, 100);

	/* More taken than the reading, or claims past it, stop at zero. */
	vm_phys_book_init(&book, 10);
	vm_phys_book_claim(&book, UINT64_MAX);
	check_u64("estimate saturated", vm_phys_book_estimate(&book), 0);
	check_true("saturated not enough", vm_phys_book_enough(&book, 1) == 0);
	check_true("saturated floor zero", vm_phys_book_enough(&book, 0) == 1);

	/* A reading made while 5 pages are settled: the reading came before the 5 were taken from the HAL, so they are subtracted once. */
	vm_phys_book_init(&book, 1000);
	t0 = vm_phys_book_refresh_start(&book);
	check_u64("refresh start", t0, 0);
	vm_phys_book_claim(&book, 5);
	vm_phys_book_settle(&book, 5);
	vm_phys_book_write_begin(&book);
	vm_phys_book_write_set(&book, t0, 1000);
	vm_phys_book_write_end(&book);
	check_u64("reading before the take", vm_phys_book_estimate(&book), 995);
	check_u64("base is the count at the start", book.base, 0);

	/* The same, with the reading made after the 5 pages were taken: they are subtracted twice, which is the safe side. */
	vm_phys_book_init(&book, 1000);
	t0 = vm_phys_book_refresh_start(&book);
	vm_phys_book_claim(&book, 5);
	vm_phys_book_settle(&book, 5);
	vm_phys_book_write_begin(&book);
	vm_phys_book_write_set(&book, t0, 995);
	vm_phys_book_write_end(&book);
	check_u64("reading after the take", vm_phys_book_estimate(&book), 990);

	/* A claim in flight when the reading is made stays in the estimate. */
	vm_phys_book_init(&book, 1000);
	t0 = vm_phys_book_refresh_start(&book);
	vm_phys_book_claim(&book, 10);
	vm_phys_book_write_begin(&book);
	vm_phys_book_write_set(&book, t0, 1000);
	vm_phys_book_write_end(&book);
	check_u64("inflight stays", vm_phys_book_estimate(&book), 990);

	/* A reading taken later replaces an older one; an older one does not replace a newer; at the same count the later one stays. */
	vm_phys_book_init(&book, 1000);
	vm_phys_book_write_set(&book, 20, 500);
	check_u64("newer snapshot", book.snapshot, 500);
	check_u64("newer base", book.base, 20);
	vm_phys_book_write_set(&book, 10, 700);
	check_u64("older dropped snapshot", book.snapshot, 500);
	check_u64("older dropped base", book.base, 20);
	vm_phys_book_write_set(&book, 20, 600);
	check_u64("same count larger replaces", book.snapshot, 600);
	vm_phys_book_write_set(&book, 20, 400);
	check_u64("same count smaller replaces", book.snapshot, 400);
	vm_phys_book_write_set(&book, 20, 800);
	check_u64("same count later reading is kept", book.snapshot, 800);
	check_u64("same count keeps the base", book.base, 20);
	vm_phys_book_write_set(&book, 21, 900);
	check_u64("later larger kept", book.snapshot, 900);
	check_u64("later larger base", book.base, 21);

	/* The estimate subtracts only what was taken after the reading. */
	book.taken = 30;
	check_u64("estimate after base", vm_phys_book_estimate(&book), 900 - 9);
}

/* The state of the interleaving check: the book, and what the reader has seen so far. */
struct torn_state {
	struct vm_phys_book book;
	uint64_t seq;
	uint64_t snapshot;
	uint64_t base;
	unsigned valid;
};

/*
 * Runs one step of the reader (0 begin, 1 read the snapshot, 2 read the
 * base, 3 ask whether the read was whole) or of the writer (4 begin, 5
 * write the snapshot, 6 write the base, 7 end).  The writer writes the two
 * fields in separate steps so that a reader can fall between them.
 */
static void
torn_step(
	struct torn_state *state,
	unsigned step)
{
	/* Takes the step. */
	switch (step) {
	case 0:
		state->seq = vm_phys_book_read_begin(&state->book);
		break;
	case 1:
		state->snapshot = state->book.snapshot;
		break;
	case 2:
		state->base = state->book.base;
		break;
	case 3:
		state->valid = vm_phys_book_read_valid(&state->book, state->seq);
		break;
	case 4:
		vm_phys_book_write_begin(&state->book);
		break;
	case 5:
		state->book.snapshot = 400;
		break;
	case 6:
		state->book.base = 50;
		break;
	default:
		vm_phys_book_write_end(&state->book);
		break;
	}
}

/* Checks every order in which a reader's four steps can fall among a writer's four: a read that is valid saw the old pair or the new one, never half of each. */
static void
test_phys_torn(void)
{
	unsigned mask;
	unsigned valid_old;
	unsigned valid_new;
	unsigned invalid;
	unsigned torn_seen;
	unsigned reader_pos;
	unsigned writer_pos;
	unsigned bit;
	unsigned orders;
	struct torn_state state;

	/* Counts how the reads end, to see that all the outcomes occur. */
	valid_old = 0;
	valid_new = 0;
	invalid = 0;
	torn_seen = 0;
	orders = 0;

	/* A mask of eight bits with four ones is the places of the reader's steps among the eight. */
	for (mask = 0;
	     mask < 256U;
	     mask++) {
		if (__builtin_popcount(mask) != 4)
			continue;
		orders++;
		memset(&state, 0, sizeof(state));
		vm_phys_book_init(&state.book, 1000);
		state.book.base = 10;
		reader_pos = 0;
		writer_pos = 4;
		for (bit = 0;
		     bit < 8;
		     bit++) {
			if ((mask & (1U << bit)) != 0)
				torn_step(&state, reader_pos++);
			else
				torn_step(&state, writer_pos++);
		}

		/* Whether the reader got half of each pair, which it must then throw away. */
		if ((state.snapshot == 1000) != (state.base == 10))
			torn_seen++;
		if (!state.valid) {
			invalid++;
			continue;
		}
		if (state.snapshot == 1000 && state.base == 10) {
			valid_old++;
		} else if (state.snapshot == 400 && state.base == 50) {
			valid_new++;
		} else {
			check_true("a valid read saw half of a pair", 0);
		}
	}
	check_u64("all 70 orders ran", orders, 70);
	check_true("some reads saw the old pair", valid_old > 0);
	check_true("some reads saw the new pair", valid_new > 0);
	check_true("some reads were discarded", invalid > 0);
	check_true("some reads were torn without the sequence", torn_seen > 0);
	check_u64("every order is counted once", valid_old + valid_new + invalid, 70);

	/* A read that began in the middle of a write is discarded even if nothing changes later. */
	vm_phys_book_init(&state.book, 100);
	vm_phys_book_write_begin(&state.book);
	state.seq = vm_phys_book_read_begin(&state.book);
	check_true("odd start is discarded", vm_phys_book_read_valid(&state.book, state.seq) == 0);
	vm_phys_book_write_end(&state.book);
	check_true("odd start stays discarded", vm_phys_book_read_valid(&state.book, state.seq) == 0);
	state.seq = vm_phys_book_read_begin(&state.book);
	check_true("later read is valid", vm_phys_book_read_valid(&state.book, state.seq) == 1);
	check_u64("sequence after one write", state.book.sequence, 2);
}

/* Checks when a refused request may try again, and the clock review. */
static void
test_shortage(void)
{
	struct vm_shortage why;

	/* A floor on frames waits for a freed page and the exact free pages to reach Lf and the request: Lf 1000, 4 pages. */
	why.cause = VM_SHORTAGE_FLOOR_FRAME;
	why.pages = 4;
	why.freed_mark = 100;
	why.ledger_mark = 7;
	check_true("frame no progress", vm_shortage_ready(&why, 100, 7, 0, 5000, 1000, 2000, 0, 0) == 0);
	check_true("frame progress short", vm_shortage_ready(&why, 101, 7, 0, 1003, 1000, 2000, 0, 0) == 0);
	check_true("frame progress enough", vm_shortage_ready(&why, 101, 7, 0, 1004, 1000, 2000, 0, 0) == 1);
	check_true("frame uses Lf, not Lk", vm_shortage_ready(&why, 101, 7, 0, 1500, 1000, 2000, 0, 0) == 1);
	check_true("frame timed no progress short", vm_shortage_ready(&why, 100, 7, 0, 1003, 1000, 2000, 0, 1) == 0);
	check_true("frame timed no progress enough", vm_shortage_ready(&why, 100, 7, 0, 1004, 1000, 2000, 0, 1) == 1);
	check_true("frame ledger is not a reason", vm_shortage_ready(&why, 100, 8, 0, 100, 1000, 2000, 0, 0) == 0);
	check_true("frame freed went back", vm_shortage_ready(&why, 99, 7, 0, 5000, 1000, 2000, 0, 0) == 0);

	/* A floor on the kernel's allocations uses Lk. */
	why.cause = VM_SHORTAGE_FLOOR_KERNEL;
	check_true("kernel Lk short", vm_shortage_ready(&why, 101, 7, 0, 2003, 1000, 2000, 0, 0) == 0);
	check_true("kernel Lk enough", vm_shortage_ready(&why, 101, 7, 0, 2004, 1000, 2000, 0, 0) == 1);
	check_true("kernel no progress", vm_shortage_ready(&why, 100, 7, 0, 9999, 1000, 2000, 0, 0) == 0);
	check_true("kernel timed", vm_shortage_ready(&why, 100, 7, 0, 2004, 1000, 2000, 0, 1) == 1);
	check_true("kernel timed short", vm_shortage_ready(&why, 100, 7, 0, 2003, 1000, 2000, 0, 1) == 0);

	/* A contiguous line of 8 pages waits for 8 pages to be freed and Lf plus 8 to be free. */
	why.cause = VM_SHORTAGE_LINE_CONTIG;
	why.pages = 8;
	check_true("line 7 freed", vm_shortage_ready(&why, 107, 7, 0, 9999, 1000, 2000, 0, 0) == 0);
	check_true("line 8 freed short", vm_shortage_ready(&why, 108, 7, 0, 1007, 1000, 2000, 0, 0) == 0);
	check_true("line 8 freed enough", vm_shortage_ready(&why, 108, 7, 0, 1008, 1000, 2000, 0, 0) == 1);
	check_true("line uses Lf", vm_shortage_ready(&why, 108, 7, 0, 1100, 1000, 5000, 0, 0) == 1);
	check_true("line 1 freed", vm_shortage_ready(&why, 101, 7, 0, 9999, 1000, 2000, 0, 0) == 0);

	/* A request the books refused waits for the books' release counter and nothing else. */
	why.cause = VM_SHORTAGE_LEDGER;
	check_true("ledger same", vm_shortage_ready(&why, 100, 7, 0, 9999, 1000, 2000, 0, 0) == 0);
	check_true("ledger same timed", vm_shortage_ready(&why, 999, 7, 0, 9999, 1000, 2000, 0, 1) == 0);
	check_true("ledger one more", vm_shortage_ready(&why, 100, 8, 0, 0, 1000, 2000, 0, 0) == 1);

	/* A floor and a request that do not fit in a count stop at the maximum and wait. */
	why.cause = VM_SHORTAGE_FLOOR_FRAME;
	why.pages = UINT64_MAX;
	check_true("wrap pages", vm_shortage_ready(&why, 101, 7, 0, 1000, 1000, 2000, 0, 0) == 0);

	/* The wait of the clock review: 10, 20, 40, 80, 160, 320, 640, then 1000 ms. */
	check_u64("review 0", vm_shortage_review_ms(0), 10);
	check_u64("review 1", vm_shortage_review_ms(1), 20);
	check_u64("review 2", vm_shortage_review_ms(2), 40);
	check_u64("review 3", vm_shortage_review_ms(3), 80);
	check_u64("review 4", vm_shortage_review_ms(4), 160);
	check_u64("review 5", vm_shortage_review_ms(5), 320);
	check_u64("review 6", vm_shortage_review_ms(6), 640);
	check_u64("review 7", vm_shortage_review_ms(7), 1000);
	check_u64("review 8", vm_shortage_review_ms(8), 1000);
	check_u64("review many", vm_shortage_review_ms(1000000), 1000);
}

/* Checks the WF token: taken without waiting, one in the system, and its arena. */
static void
test_wf_token(void)
{
	struct vm_io_token_shape shape;
	struct vm_io_token_state token;
	uint64_t slot;
	uint64_t slots[20];
	unsigned index;

	/* Only WF is a kind that nobody waits for. */
	check_true("F may be waited for", vm_io_token_kind_try_only(VM_IO_TOKEN_F) == 0);
	check_true("W may be waited for", vm_io_token_kind_try_only(VM_IO_TOKEN_W) == 0);
	check_true("W pageout may be waited for", vm_io_token_kind_try_only(VM_IO_TOKEN_W_PAGEOUT) == 0);
	check_true("WJ may be waited for", vm_io_token_kind_try_only(VM_IO_TOKEN_WJ) == 0);
	check_true("WF is only tried", vm_io_token_kind_try_only(VM_IO_TOKEN_WF) == 1);

	/* The one WF token is taken at once, and a second try is refused at once and changes nothing. */
	shape = vm_io_token_shape_for(VM_IO_TOKEN_WF);
	vm_io_token_init(&token, &shape);
	check_u64("wf take", vm_io_token_take(&token), 0);
	check_u64("wf take busy", vm_io_token_take(&token), -1);
	check_u64("wf busy state", token.state, VM_IO_TOKEN_STATE_IN_USE);
	check_u64("wf busy nest", token.nest, 1);
	check_u64("wf budget 51", vm_io_token_charge(&token, 51), 0);
	check_u64("wf budget 52 refused", vm_io_token_charge(&token, 1), ENOSPC);
	check_u64("wf uncharge", vm_io_token_uncharge(&token, 51), 0);

	/* A WF token whose holder has left but whose block is alive is not free to take. */
	check_u64("wf alloc", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_OK);
	check_u64("wf put with a block", vm_io_token_put(&token), VM_IO_TOKEN_DRAINING);
	check_u64("wf draining take", vm_io_token_take(&token), -1);
	check_u64("wf block back frees it", vm_io_token_free_slot(&token, slot), VM_IO_TOKEN_FREED);
	check_u64("wf take again", vm_io_token_take(&token), 0);
	check_u64("wf put", vm_io_token_put(&token), VM_IO_TOKEN_FREED);

	/* Two large slots and 16 small pages; the slots are numbered 0, 1 and 2..17. */
	check_u64("wf take for slots", vm_io_token_take(&token), 0);
	check_u64("wf large 0", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_OK);
	check_u64("wf large 0 slot", slot, 0);
	check_u64("wf large 1", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_OK);
	check_u64("wf large 1 slot", slot, 1);
	check_u64("wf large 2 refused", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_NO_SLOT);
	for (index = 0;
	     index < 16;
	     index++) {
		check_u64("wf small", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slots[index]), VM_IO_ALLOC_OK);
		check_u64("wf small slot", slots[index], 2 + index);
	}
	check_u64("wf both large slots used, no small", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_NO_SLOT);
	check_u64("wf live", token.live, 18);
	check_u64("wf the end of the arena", vm_io_arena_slot_page(&shape, 17, 17), 34 + 15);
	check_u64("wf no slot 18", vm_io_arena_slot_page(&shape, 17, 18), UINT64_MAX);
}

/* Checks that a block of one page that finds no small page takes a free large slot, and that nothing else changes. */
static void
test_arena_fallback(void)
{
	struct vm_io_token_shape shape;
	struct vm_io_token_state token;
	uint64_t slot;
	uint64_t slots[16];
	unsigned index;

	/* A write token has one large slot and 16 small pages: the 17th block of one page takes the large slot. */
	shape = vm_io_token_shape_for(VM_IO_TOKEN_W);
	vm_io_token_init(&token, &shape);
	check_u64("w take", vm_io_token_take(&token), 0);
	for (index = 0;
	     index < 16;
	     index++)
		check_u64("w small", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slots[index]), VM_IO_ALLOC_OK);
	check_u64("w 17th small", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("w 17th small in the large slot", slot, 0);
	check_u64("w large bit", token.large_used, 1);
	check_u64("w live 17", token.live, 17);
	check_u64("w 18th small refused", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_NO_SLOT);
	check_u64("w large refused", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_NO_SLOT);

	/* Giving it back leaves the slot a large one: a large block takes it and a small block still takes the small pages first. */
	check_u64("w give the large slot back", vm_io_token_free_slot(&token, 0), VM_IO_TOKEN_STILL);
	check_u64("w large bit cleared", token.large_used, 0);
	check_u64("w large block", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_OK);
	check_u64("w large block slot", slot, 0);
	check_u64("w free it", vm_io_token_free_slot(&token, 0), VM_IO_TOKEN_STILL);
	check_u64("w free a small page", vm_io_token_free_slot(&token, 1 + 5), VM_IO_TOKEN_STILL);
	check_u64("w small prefers a small page", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("w small page slot", slot, 1 + 5);
	check_u64("w large bit still clear", token.large_used, 0);

	/* A large block never takes a small page: the large slot used, a small page free, the large block is refused. */
	check_u64("w large block 2", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_OK);
	check_u64("w free a small page 2", vm_io_token_free_slot(&token, 1 + 3), VM_IO_TOKEN_STILL);
	check_u64("w large refused with a small page free", vm_io_token_alloc(&token, VM_IO_ARENA_LARGE, &slot), VM_IO_ALLOC_NO_SLOT);

	/* A draining token whose last block is the small one in a large slot is freed by giving that slot back. */
	check_u64("w free the large block", vm_io_token_free_slot(&token, 0), VM_IO_TOKEN_STILL);
	for (index = 0;
	     index < 16;
	     index++) {
		if (index == 3)
			continue;
		check_u64("w free small", vm_io_token_free_slot(&token, 1 + index), VM_IO_TOKEN_STILL);
	}
	check_u64("w live 0", token.live, 0);
	for (index = 0;
	     index < 17;
	     index++)
		check_u64("w refill", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("w put while 17 are alive", vm_io_token_put(&token), VM_IO_TOKEN_DRAINING);
	check_u64("w the small block in the large slot ends the drain", vm_io_token_free_slot(&token, 0), VM_IO_TOKEN_STILL);
	for (index = 0;
	     index < 16;
	     index++) {
		if (index == 15)
			check_u64("w last block frees", vm_io_token_free_slot(&token, 1 + index), VM_IO_TOKEN_FREED);
		else
			check_u64("w block", vm_io_token_free_slot(&token, 1 + index), VM_IO_TOKEN_STILL);
	}

	/* A read token has no large slot: the 17th block of one page is refused. */
	shape = vm_io_token_shape_for(VM_IO_TOKEN_F);
	vm_io_token_init(&token, &shape);
	check_u64("f take", vm_io_token_take(&token), 0);
	for (index = 0;
	     index < 16;
	     index++)
		check_u64("f small", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_OK);
	check_u64("f 17th small refused", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_NO_SLOT);

	/* A token that nobody holds and a block too big are answered as before. */
	vm_io_token_init(&token, &shape);
	check_u64("free token small", vm_io_token_alloc(&token, VM_IO_ARENA_SMALL, &slot), VM_IO_ALLOC_NOT_HELD);
	check_u64("take again", vm_io_token_take(&token), 0);
	check_u64("too big", vm_io_token_alloc(&token, VM_IO_ARENA_TOO_BIG, &slot), VM_IO_ALLOC_TOO_BIG);
}

/* Checks the bound on the lines below the floor together with the frames of tmpfs that are owed. */
static void
test_floor_debt(void)
{
	/* The sum of the lines, the debt and the new pages may reach Rline (1176 here) and not pass it. */
	check_true("debt edge", vm_line_below_allowed(1000, 100, 76, 1176) == 1);
	check_true("debt one over", vm_line_below_allowed(1000, 100, 77, 1176) == 0);
	check_true("lines count", vm_line_below_allowed(1001, 100, 76, 1176) == 0);
	check_true("debt counts", vm_line_below_allowed(1000, 101, 76, 1176) == 0);
	check_true("debt alone at the edge", vm_line_below_allowed(0, 1176, 0, 1176) == 1);
	check_true("debt alone one over", vm_line_below_allowed(0, 1177, 0, 1176) == 0);
	check_true("debt alone then one page", vm_line_below_allowed(0, 1176, 1, 1176) == 0);
	check_true("lines alone at the edge", vm_line_below_allowed(1176, 0, 0, 1176) == 1);
	check_true("lines and debt split the edge", vm_line_below_allowed(588, 588, 0, 1176) == 1);
	check_true("lines and debt split over", vm_line_below_allowed(588, 589, 0, 1176) == 0);
	check_true("no debt is the old bound", vm_line_below_allowed(1100, 0, 76, 1176) == 1);
	check_true("no debt one over", vm_line_below_allowed(1100, 0, 77, 1176) == 0);

	/* A rline of 0 allows nothing, but a request for nothing with nothing below. */
	check_true("rline 0 empty", vm_line_below_allowed(0, 0, 0, 0) == 1);
	check_true("rline 0 one page", vm_line_below_allowed(0, 0, 1, 0) == 0);
	check_true("rline 0 one debt", vm_line_below_allowed(0, 1, 0, 0) == 0);

	/* Counts that do not fit stop at the maximum and are refused. */
	check_true("saturated debt", vm_line_below_allowed(0, UINT64_MAX, 1, 1176) == 0);
	check_true("saturated lines and debt", vm_line_below_allowed(UINT64_MAX, UINT64_MAX, 0, 1176) == 0);
	check_true("saturated pages", vm_line_below_allowed(1, 1, UINT64_MAX, 1176) == 0);
	check_true("saturated lines", vm_line_below_allowed(UINT64_MAX, 1, 0, 1176) == 0);
}

/* Checks when a write that found no memory and no WF token may try again. */
static void
test_io_fallback_wait(void)
{
	struct vm_shortage why;

	/* The request was refused when WF had been returned 5 times. */
	why.cause = VM_SHORTAGE_IO_FALLBACK;
	why.pages = 1;
	why.freed_mark = 100;
	why.ledger_mark = 7;
	why.wf_mark = 5;

	/* Nothing returned and a clock review does not ask whether WF is free: no. */
	check_true("fallback same, busy", vm_shortage_ready(&why, 100, 7, 5, 9999, 1000, 2000, 0, 0) == 0);
	check_true("fallback same, free, not a review", vm_shortage_ready(&why, 100, 7, 5, 9999, 1000, 2000, 1, 0) == 0);
	check_true("fallback same, busy, review", vm_shortage_ready(&why, 100, 7, 5, 9999, 1000, 2000, 0, 1) == 0);

	/* A return of WF is enough, whatever the memory is. */
	check_true("fallback returned", vm_shortage_ready(&why, 100, 7, 6, 0, 1000, 2000, 0, 0) == 1);
	check_true("fallback returned, review", vm_shortage_ready(&why, 100, 7, 6, 0, 1000, 2000, 0, 1) == 1);
	check_true("fallback returned long ago", vm_shortage_ready(&why, 100, 7, 500, 0, 1000, 2000, 0, 0) == 1);
	check_true("fallback count went back", vm_shortage_ready(&why, 100, 7, 4, 9999, 1000, 2000, 1, 0) == 0);

	/* A review by the clock finds WF free. */
	check_true("fallback review, free", vm_shortage_ready(&why, 100, 7, 5, 0, 1000, 2000, 1, 1) == 1);
	check_true("fallback review, busy", vm_shortage_ready(&why, 100, 7, 5, 9999, 1000, 2000, 0, 1) == 0);

	/* Freed pages and the books' releases do not wake it. */
	check_true("fallback freed pages", vm_shortage_ready(&why, 999, 7, 5, 9999, 1000, 2000, 0, 0) == 0);
	check_true("fallback ledger", vm_shortage_ready(&why, 100, 8, 5, 9999, 1000, 2000, 0, 0) == 0);

	/* The returns of WF wake no other cause. */
	why.cause = VM_SHORTAGE_FLOOR_FRAME;
	why.pages = 4;
	check_true("frame ignores WF", vm_shortage_ready(&why, 100, 7, 99, 5000, 1000, 2000, 1, 1) == 1);
	check_true("frame ignores WF returns", vm_shortage_ready(&why, 100, 7, 99, 1003, 1000, 2000, 1, 1) == 0);
	check_true("frame no progress ignores WF", vm_shortage_ready(&why, 100, 7, 99, 5000, 1000, 2000, 1, 0) == 0);
	why.cause = VM_SHORTAGE_FLOOR_KERNEL;
	check_true("kernel ignores WF", vm_shortage_ready(&why, 100, 7, 99, 5000, 1000, 2000, 1, 0) == 0);
	why.cause = VM_SHORTAGE_LINE_CONTIG;
	check_true("line ignores WF", vm_shortage_ready(&why, 101, 7, 99, 5000, 1000, 2000, 1, 1) == 0);
	why.cause = VM_SHORTAGE_LEDGER;
	check_true("ledger ignores WF", vm_shortage_ready(&why, 100, 7, 99, 9999, 1000, 2000, 1, 1) == 0);
}

/* Checks the bound of a frame of tmpfs below the floor: Rline 1176 here, so the debt may be 1176 - 53 = 1123 at most. */
static void
test_tmpfs_below(void)
{
	/* The debt and this frame and a token's 52 pages fit in Rline: the edge is at rline - 53. */
	check_true("tmpfs debt at the edge", vm_tmpfs_below_allowed(0, 1123, 1176) == 1);
	check_true("tmpfs debt one over", vm_tmpfs_below_allowed(0, 1124, 1176) == 0);
	check_true("tmpfs no debt", vm_tmpfs_below_allowed(0, 0, 1176) == 1);
	check_true("tmpfs debt one under", vm_tmpfs_below_allowed(0, 1122, 1176) == 1);

	/* The lines come under the first bound: the sum with the frame stays in Rline. */
	check_true("tmpfs lines at the edge", vm_tmpfs_below_allowed(1175, 0, 1176) == 1);
	check_true("tmpfs lines one over", vm_tmpfs_below_allowed(1176, 0, 1176) == 0);
	check_true("tmpfs lines and debt at the edge", vm_tmpfs_below_allowed(53, 1122, 1176) == 1);
	check_true("tmpfs lines and debt one over", vm_tmpfs_below_allowed(54, 1122, 1176) == 0);
	check_true("tmpfs lines and debt one over (debt)", vm_tmpfs_below_allowed(53, 1123, 1176) == 0);
	check_true("tmpfs lines do not count in the second bound", vm_tmpfs_below_allowed(1000, 100, 1176) == 1);

	/* A bound that fails alone is enough to refuse: the first with a small debt, the second with no lines. */
	check_true("tmpfs first bound alone", vm_tmpfs_below_allowed(1176, 0, 1176) == 0);
	check_true("tmpfs second bound alone", vm_tmpfs_below_allowed(0, 1124, 1176) == 0);

	/* An Rline of 52 or less leaves no room for the frame; 53 allows the first frame only. */
	check_true("tmpfs rline 52", vm_tmpfs_below_allowed(0, 0, 52) == 0);
	check_true("tmpfs rline 51", vm_tmpfs_below_allowed(0, 0, 51) == 0);
	check_true("tmpfs rline 1", vm_tmpfs_below_allowed(0, 0, 1) == 0);
	check_true("tmpfs rline 0", vm_tmpfs_below_allowed(0, 0, 0) == 0);
	check_true("tmpfs rline 53", vm_tmpfs_below_allowed(0, 0, 53) == 1);
	check_true("tmpfs rline 53 one debt", vm_tmpfs_below_allowed(0, 1, 53) == 0);
	check_true("tmpfs rline 53 one line", vm_tmpfs_below_allowed(1, 0, 53) == 1);
	check_true("tmpfs rline 54 one debt", vm_tmpfs_below_allowed(0, 1, 54) == 1);
	check_true("tmpfs rline 54 two debt", vm_tmpfs_below_allowed(0, 2, 54) == 0);

	/* The smallest build (Rline 154): the debt may be 101. */
	check_true("tmpfs min edge", vm_tmpfs_below_allowed(0, 101, 154) == 1);
	check_true("tmpfs min over", vm_tmpfs_below_allowed(0, 102, 154) == 0);

	/* A frame of tmpfs has the same bound for lines as one page of the cache, but not the same as the page itself. */
	check_true("tmpfs is stricter than a line", vm_line_below_allowed(0, 1124, 1, 1176) == 1);
	check_true("tmpfs is stricter than a line (frame)", vm_tmpfs_below_allowed(0, 1124, 1176) == 0);
	check_true("a line is not changed", vm_line_below_allowed(0, 1175, 1, 1176) == 1);
	check_true("a line is not changed (over)", vm_line_below_allowed(0, 1176, 1, 1176) == 0);

	/* Counts that do not fit stop at the maximum and are refused, even where Rline is the maximum. */
	check_true("tmpfs saturated debt", vm_tmpfs_below_allowed(0, UINT64_MAX, 1176) == 0);
	check_true("tmpfs saturated lines", vm_tmpfs_below_allowed(UINT64_MAX, 0, 1176) == 0);
	check_true("tmpfs saturated both", vm_tmpfs_below_allowed(UINT64_MAX, UINT64_MAX, 1176) == 0);
	check_true("tmpfs saturated debt, rline max", vm_tmpfs_below_allowed(0, UINT64_MAX, UINT64_MAX) == 0);
	check_true("tmpfs debt just under max, rline max", vm_tmpfs_below_allowed(0, UINT64_MAX - 1, UINT64_MAX) == 0);
	check_true("tmpfs debt at the edge, rline max", vm_tmpfs_below_allowed(0, UINT64_MAX - 53, UINT64_MAX) == 1);
	check_true("tmpfs debt one over, rline max", vm_tmpfs_below_allowed(0, UINT64_MAX - 52, UINT64_MAX) == 0);

	/* The budget of one token is the 52 of a write: 51 lines and a frame of tmpfs. */
	check_u64("budget max", VM_IO_BUDGET_MAX_PAGES, 52);
	check_u64("budget max is the write's", VM_IO_BUDGET_MAX_PAGES, vm_io_token_shape_for(VM_IO_TOKEN_W).budget);
}

/* Checks the cause that has no condition but the clock. */
static void
test_timed_cause(void)
{
	struct vm_shortage why;

	/* A request with no cause to name is ready at a review by the clock and at no other time. */
	why.cause = VM_SHORTAGE_TIMED;
	why.pages = 1;
	why.freed_mark = 100;
	why.ledger_mark = 7;
	why.wf_mark = 5;
	check_true("timed, not a review", vm_shortage_ready(&why, 100, 7, 5, 0, 1000, 2000, 0, 0) == 0);
	check_true("timed, a review", vm_shortage_ready(&why, 100, 7, 5, 0, 1000, 2000, 0, 1) == 1);

	/* Nothing else is looked at: not the freed pages, the books, the returns of WF, the free pages or WF itself. */
	check_true("timed ignores freed pages", vm_shortage_ready(&why, 9999, 7, 5, 9999, 1000, 2000, 1, 0) == 0);
	check_true("timed ignores the books", vm_shortage_ready(&why, 100, 9999, 5, 9999, 1000, 2000, 1, 0) == 0);
	check_true("timed ignores returns of WF", vm_shortage_ready(&why, 100, 7, 9999, 9999, 1000, 2000, 1, 0) == 0);
	check_true("timed ignores a free WF", vm_shortage_ready(&why, 100, 7, 5, 9999, 1000, 2000, 1, 0) == 0);
	check_true("timed ignores exact free", vm_shortage_ready(&why, 999, 8, 6, UINT64_MAX, 0, 0, 1, 0) == 0);
	check_true("review ignores no free pages", vm_shortage_ready(&why, 100, 7, 5, 0, 1000, 2000, 0, 1) == 1);
	check_true("review ignores freed going back", vm_shortage_ready(&why, 0, 0, 0, 0, UINT64_MAX, UINT64_MAX, 0, 1) == 1);
	check_true("review ignores a huge request", vm_shortage_ready(&why, 100, 7, 5, 0, 1000, 2000, 0, 7) == 1);
	why.pages = UINT64_MAX;
	check_true("review ignores a request that wraps", vm_shortage_ready(&why, 100, 7, 5, 0, 1000, 2000, 0, 1) == 1);
	check_true("not a review, a request that wraps", vm_shortage_ready(&why, 100, 7, 5, UINT64_MAX, 0, 0, 1, 0) == 0);

	/* The other causes do not take this branch: at a review with nothing in their own condition they stay waiting. */
	why.pages = 4;
	why.cause = VM_SHORTAGE_FLOOR_FRAME;
	check_true("frame at a review, no memory", vm_shortage_ready(&why, 100, 7, 5, 0, 1000, 2000, 1, 1) == 0);
	why.cause = VM_SHORTAGE_FLOOR_KERNEL;
	check_true("kernel at a review, no memory", vm_shortage_ready(&why, 100, 7, 5, 0, 1000, 2000, 1, 1) == 0);
	why.cause = VM_SHORTAGE_LINE_CONTIG;
	check_true("line at a review, no memory", vm_shortage_ready(&why, 100, 7, 5, 0, 1000, 2000, 1, 1) == 0);
	why.cause = VM_SHORTAGE_LEDGER;
	check_true("ledger at a review, no release", vm_shortage_ready(&why, 999, 7, 99, 9999, 1000, 2000, 1, 1) == 0);
	why.cause = VM_SHORTAGE_IO_FALLBACK;
	check_true("fallback at a review, WF busy", vm_shortage_ready(&why, 999, 8, 5, 9999, 1000, 2000, 0, 1) == 0);

	/* The causes are told apart: TIMED is a cause of its own. */
	check_true("timed is its own cause", VM_SHORTAGE_TIMED != VM_SHORTAGE_IO_FALLBACK);
	check_true("timed is the last cause", VM_SHORTAGE_TIMED > VM_SHORTAGE_IO_FALLBACK);
}

/* Checks the floors of the smallest build (one W token, shared by the writes and the journal). */
static void
test_floors_min(void)
{
	struct vm_floor_input input;
	struct vm_floors floors;

	/* One F token and one W token: the shared token counts the larger arena (the journal's 66) and the larger budget (the write's 52), once; Rline 51 + 52 + 51 = 154, arena 16 + 66 + 50 = 132. */
	input = floor_input_by_hand(1, 1, 4, 256);
	floors = vm_commit_limits_compute(&input);
	check_u64("min rline", floors.rline, 154);
	check_u64("min arena", floors.arena_pages, 132);
	check_u64("min lk", floors.lk, 154 + 32);
	check_u64("min rres", floors.rres, floors.lf + 32 + 1);

	/* Each F token adds 51 and 16, and nothing else moves. */
	input = floor_input_by_hand(2, 1, 4, 256);
	floors = vm_commit_limits_compute(&input);
	check_u64("min two f rline", floors.rline, 154 + 51);
	check_u64("min two f arena", floors.arena_pages, 132 + 16);

	/* The WF token adds 51 and 50. */
	input = floor_input_by_hand(1, 1, 4, 256);
	input.token_wf = 0;
	floors = vm_commit_limits_compute(&input);
	check_u64("min no wf rline", floors.rline, 154 - 51);
	check_u64("min no wf arena", floors.arena_pages, 132 - 50);

	/* The larger of the two is taken for each: the budget of the journal if it is larger, the arena of the write if it is larger. */
	input = floor_input_by_hand(1, 1, 4, 256);
	input.shape_wj.budget = 60;
	floors = vm_commit_limits_compute(&input);
	check_u64("min journal budget larger", floors.rline, 51 + 60 + 51);
	check_u64("min journal budget larger, arena", floors.arena_pages, 132);
	input = floor_input_by_hand(1, 1, 4, 256);
	input.shape_wj.large_slots = 0;
	input.shape_wj.small_pages = 0;
	floors = vm_commit_limits_compute(&input);
	check_u64("min write arena larger", floors.arena_pages, 16 + 33 + 50);
	check_u64("min write arena larger, rline", floors.rline, 154);
	input = floor_input_by_hand(1, 1, 4, 256);
	input.shape_w.small_pages = 100;
	floors = vm_commit_limits_compute(&input);
	check_u64("min write arena much larger", floors.arena_pages, 16 + 117 + 50);

	/* The shared token is not counted as a write and a journal: a second W token or none is counted the usual way. */
	input = floor_input_by_hand(1, 2, 4, 256);
	floors = vm_commit_limits_compute(&input);
	check_u64("two w rline", floors.rline, 51 + 52 + 51 + 51);
	check_u64("two w arena", floors.arena_pages, 16 + 33 + 66 + 50);
	input = floor_input_by_hand(1, 0, 4, 256);
	floors = vm_commit_limits_compute(&input);
	check_u64("no w rline, one f", floors.rline, 51 + 51 + 51);
	check_u64("no w arena, one f", floors.arena_pages, 16 + 66 + 50);
	input.shape_wj.large_slots = 0;
	input.shape_wj.small_pages = 0;
	input.shape_wj.budget = 0;
	floors = vm_commit_limits_compute(&input);
	check_u64("no w arena, a journal of no arena", floors.arena_pages, 16 + 0 + 50);
	check_u64("no w rline, a journal of no budget", floors.rline, 51 + 0 + 51);

	/* The usual machines are not changed by the rule of the smallest build. */
	input = floor_input_by_hand(18, 4, 8, 4096);
	floors = vm_commit_limits_compute(&input);
	check_machine("8G (min rule)", &floors, 1176, 64, 1240, 620, 4096, 4161, 503);
	input = floor_input_by_hand(34, 4, 16, 1024);
	floors = vm_commit_limits_compute(&input);
	check_machine("2G (min rule)", &floors, 1992, 128, 2120, 1060, 3180, 3309, 759);
	input = floor_input_by_hand(2, 3, 4, 256);
	floors = vm_commit_limits_compute(&input);
	check_machine("512M (min rule)", &floors, 308, 32, 340, 256, 596, 629, 214);
	input = vm_floor_input_for(16, 524288, 0);
	floors = vm_commit_limits_compute(&input);
	check_machine("2G helper (min rule)", &floors, 1992, 128, 2120, 1060, 3180, 3309, 759);
	input = vm_floor_input_for(4, 131072, 1);
	floors = vm_commit_limits_compute(&input);
	check_machine("512M helper (min rule)", &floors, 308, 32, 340, 256, 596, 629, 214);

	/* The smallest build saturates like the others. */
	input = floor_input_by_hand(UINT64_MAX, 1, UINT64_MAX, UINT64_MAX);
	floors = vm_commit_limits_compute(&input);
	check_u64("min max rline", floors.rline, UINT64_MAX);
	check_u64("min max arena", floors.arena_pages, UINT64_MAX);
}

/* Checks which errors of a write may pass. */
static void
test_transient(void)
{
	/* The five that pass. */
	check_true("EAGAIN", vm_writeback_error_transient(EAGAIN) == 1);
	check_true("ENOMEM", vm_writeback_error_transient(ENOMEM) == 1);
	check_true("ENOBUFS", vm_writeback_error_transient(ENOBUFS) == 1);
	check_true("EBUSY", vm_writeback_error_transient(EBUSY) == 1);
	check_true("EINTR", vm_writeback_error_transient(EINTR) == 1);

	/* The others last. */
	check_true("0", vm_writeback_error_transient(0) == 0);
	check_true("EIO", vm_writeback_error_transient(EIO) == 0);
	check_true("ENOSPC", vm_writeback_error_transient(ENOSPC) == 0);
	check_true("EINVAL", vm_writeback_error_transient(EINVAL) == 0);
	check_true("EROFS", vm_writeback_error_transient(EROFS) == 0);
	check_true("ENOENT", vm_writeback_error_transient(ENOENT) == 0);
	check_true("EFAULT", vm_writeback_error_transient(EFAULT) == 0);
	check_true("negative EAGAIN", vm_writeback_error_transient(-EAGAIN) == 0);
}

/* Checks what a fork takes before it maps a run. */
static void
test_fork_prealloc(void)
{
	struct vm_pt_shape x86;
	struct vm_pt_shape riscv;

	x86 = vm_pt_shape_for_arch(VM_PT_ARCH_X86_64);
	riscv = vm_pt_shape_for_arch(VM_PT_ARCH_RISCV64);

	/* One page: 6 pages by the pages (2 for each of 3 levels), and 3 tables (6 pages) by the tables. */
	check_u64("one page", vm_fork_prealloc_pages(0, PAGE, &x86), 6);

	/* A whole leaf table of 512 pages needs 3 tables: 6 pages, not 3072. */
	check_u64("2 MiB run", vm_fork_prealloc_pages(MIB2, 2 * MIB2, &x86), 6);

	/* Two pages across a 2 MiB boundary: 4 tables (8 pages), under 12 by the pages. */
	check_u64("across 2 MiB", vm_fork_prealloc_pages(MIB2 - PAGE, MIB2 + PAGE, &x86), 8);

	/* Two pages across a 1 GiB boundary: 5 tables, 10 pages, under 12. */
	check_u64("across 1 GiB", vm_fork_prealloc_pages(GIB1 - PAGE, GIB1 + PAGE, &x86), 10);

	/* Two pages across a 512 GiB boundary: 6 tables, 12 pages, the same as by the pages. */
	check_u64("across 512 GiB", vm_fork_prealloc_pages(GIB512 - PAGE, GIB512 + PAGE, &x86), 12);

	/* Four pages in one table: 3 tables, 6 pages, under 24. */
	check_u64("four pages", vm_fork_prealloc_pages(0, 4 * PAGE, &x86), 6);

	/* Two levels (riscv64): one page is 2 tables, 4 pages. */
	check_u64("riscv one page", vm_fork_prealloc_pages(0, PAGE, &riscv), 4);
	check_u64("riscv two pages across 2 MiB", vm_fork_prealloc_pages(MIB2 - PAGE, MIB2 + PAGE, &riscv), 6);

	/* A run that does not start on a page touches the pages it overlaps: 2 pages here, 8 by the tables. */
	check_u64("unaligned run", vm_fork_prealloc_pages(MIB2 - PAGE / 2, MIB2 + PAGE / 2, &x86), 8);
	check_u64("unaligned run riscv", vm_fork_prealloc_pages(MIB2 - PAGE / 2, MIB2 + PAGE / 2, &riscv), 6);

	/* An empty run takes nothing. */
	check_u64("empty run", vm_fork_prealloc_pages(PAGE, PAGE, &x86), 0);
	check_u64("backwards run", vm_fork_prealloc_pages(2 * PAGE, PAGE, &x86), 0);

	/* A run of the whole space stays finite. */
	check_true("whole space", vm_fork_prealloc_pages(0, UINT64_MAX, &x86) > 0);
}

/* Checks the pinned book: each kind on its own, the total, the underflow and the limits. */
static void
test_pinned(void)
{
	struct vm_pinned_book book;
	struct vm_commit_limits limits;
	unsigned refused;
	unsigned kind;

	memset(&book, 0, sizeof(book));

	/* Each kind counts on its own and the total is their sum. */
	for (kind = 0;
	     kind < VM_PINNED_KIND_COUNT;
	     kind++)
		vm_pinned_add(&book, (enum vm_pinned_kind)kind, 10U + kind);
	for (kind = 0;
	     kind < VM_PINNED_KIND_COUNT;
	     kind++)
		check_u64("kind value", book.kind[kind], 10U + kind);
	check_u64("total of 10 kinds", vm_pinned_total(&book), 10 * 10 + 45);

	/* Giving back exactly what a kind holds empties it and leaves the others. */
	check_u64("sub exact", vm_pinned_sub(&book, VM_PINNED_PT, 14), 0);
	check_u64("pt empty", book.kind[VM_PINNED_PT], 0);
	check_u64("meta kept", book.kind[VM_PINNED_META], 13);
	check_u64("total after sub", vm_pinned_total(&book), 10 * 10 + 45 - 14);

	/* Giving back more than a kind holds is refused and changes nothing, even when another kind could cover it. */
	check_u64("sub one over", vm_pinned_sub(&book, VM_PINNED_PT, 1), -1);
	check_u64("sub over unchanged", book.kind[VM_PINNED_PT], 0);
	check_u64("sub over meta", vm_pinned_sub(&book, VM_PINNED_META, 14), -1);
	check_u64("sub over meta unchanged", book.kind[VM_PINNED_META], 13);
	check_u64("sub meta exact", vm_pinned_sub(&book, VM_PINNED_META, 13), 0);
	check_u64("sub zero of empty", vm_pinned_sub(&book, VM_PINNED_META, 0), 0);
	check_u64("sub max", vm_pinned_sub(&book, VM_PINNED_KERNEL, UINT64_MAX), -1);

	/* A kind that does not exist is refused, and adding to it does nothing. */
	check_u64("sub no kind", vm_pinned_sub(&book, VM_PINNED_KIND_COUNT, 0), -1);
	vm_pinned_add(&book, VM_PINNED_KIND_COUNT, 5);
	check_u64("total unchanged by no kind", vm_pinned_total(&book), 10 * 10 + 45 - 14 - 13);

	/* Sums that do not fit stop at the maximum. */
	vm_pinned_add(&book, VM_PINNED_KERNEL, UINT64_MAX);
	check_u64("kernel at max", book.kind[VM_PINNED_KERNEL], UINT64_MAX);
	check_u64("total at max", vm_pinned_total(&book), UINT64_MAX);

	/* A pin goes through the limits of the machine and is added only when they allow it. */
	memset(&book, 0, sizeof(book));
	limits.t_limit = 1000;
	limits.p_limit = 600;
	limits.wmin = 0;
	limits.root_t = 100;
	limits.root_p = 50;
	limits.kernel_share = 0;
	refused = 9;
	check_u64("try user ok", vm_pinned_try_add(&book, VM_PINNED_KERNEL, 550, VM_COMMIT_ACTOR_USER, &limits, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("try user added", book.kind[VM_PINNED_KERNEL], 550);
	check_u64("try user refused flag", refused, 0);
	check_u64("try user over", vm_pinned_try_add(&book, VM_PINNED_PIN, 1, VM_COMMIT_ACTOR_USER, &limits, 0, &refused), VM_COMMIT_CHECK_OVER_P);
	check_u64("try user over not added", book.kind[VM_PINNED_PIN], 0);
	check_u64("try user over flag", refused, 1);
	check_u64("try priv uses the reserve", vm_pinned_try_add(&book, VM_PINNED_PIN, 50, VM_COMMIT_ACTOR_PRIV, &limits, 0, &refused), VM_COMMIT_CHECK_OK);
	check_u64("try priv added", book.kind[VM_PINNED_PIN], 50);
	check_u64("try priv over", vm_pinned_try_add(&book, VM_PINNED_PIN, 1, VM_COMMIT_ACTOR_PRIV, &limits, 0, &refused), VM_COMMIT_CHECK_OVER_P);
	check_u64("try priv over not added", book.kind[VM_PINNED_PIN], 50);

	/* The anonymous reservation counts against T together with the pinned total. */
	check_u64("try over t by anon", vm_pinned_try_add(&book, VM_PINNED_THREAD, 0, VM_COMMIT_ACTOR_PRIV, &limits, 1000, &refused), VM_COMMIT_CHECK_OK);
	memset(&book, 0, sizeof(book));
	check_u64("try t by anon", vm_pinned_try_add(&book, VM_PINNED_THREAD, 11, VM_COMMIT_ACTOR_USER, &limits, 890, &refused), VM_COMMIT_CHECK_OVER_T);
	check_u64("try t by anon ok", vm_pinned_try_add(&book, VM_PINNED_THREAD, 10, VM_COMMIT_ACTOR_USER, &limits, 890, &refused), VM_COMMIT_CHECK_OK);
	check_u64("try t by anon added", book.kind[VM_PINNED_THREAD], 10);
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
	test_kernel_share();
	test_saturation();
	test_floors();
	test_arena();
	test_token();
	test_phys();
	test_phys_torn();
	test_shortage();
	test_transient();
	test_wf_token();
	test_arena_fallback();
	test_floor_debt();
	test_io_fallback_wait();
	test_tmpfs_below();
	test_timed_cause();
	test_floors_min();
	test_fork_prealloc();
	test_pinned();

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
