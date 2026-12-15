/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure arithmetic of the commit books (see vm-commit-logic.h).
 *
 * No function here touches shared state, so each one can be checked at its
 * edges in a host test.
 */

#include "vm-commit-logic.h"

/* The most a count can reach; sums and products stop here instead of wrapping. */
#define VM_LOGIC_COUNT_MAX	UINT64_MAX

/* Forward declarations. */
static uint64_t vm_logic_add(uint64_t left, uint64_t right);
static uint64_t vm_logic_sub(uint64_t left, uint64_t right);
static uint64_t vm_logic_mul(uint64_t left, uint64_t right);
static uint64_t vm_logic_ceil_div(uint64_t value, uint64_t divisor);
static uint64_t vm_logic_max(uint64_t left, uint64_t right);
static uint64_t vm_logic_min(uint64_t left, uint64_t right);
static unsigned vm_pt_levels_of(const struct vm_pt_shape *shape);
static uint64_t vm_pt_edge_delta(const struct vm_pt_edge *prev, uint64_t start, uint64_t end, const struct vm_pt_edge *next, const struct vm_pt_shape *shape);
static enum vm_commit_check vm_commit_check_against(uint64_t t_limit, uint64_t p_limit, uint64_t anon, uint64_t pinned, uint64_t add_anon, uint64_t add_pinned);

/*
 * Gives the table depth of an architecture.
 *
 * x86_64 (47-bit user space) and arm64 (48-bit) have three levels of tables
 * below the root; riscv64 Sv39 has two.  An architecture the books do not
 * know gets the deepest shape, so that its address spaces are charged more
 * rather than less.
 */
struct vm_pt_shape
vm_pt_shape_for_arch(
	enum vm_pt_arch arch)
{
	struct vm_pt_shape shape;

	/* Every level is 512 times as wide as the one below it, starting at a 2 MiB leaf table. */
	shape.levels = 3U;
	shape.shift[0] = 21U;
	shape.shift[1] = 30U;
	shape.shift[2] = 39U;

	/* Sv39 has a root that covers 1 GiB an entry, so only two levels lie below it. */
	if (arch == VM_PT_ARCH_RISCV64)
		shape.levels = 2U;

	/* Succeeded: the shape of the architecture. */
	return shape;
}

/*
 * Counts the tables that [start, end) alone needs below the root.
 *
 * end is exclusive.  An empty range needs none.
 */
uint64_t
vm_pt_tables_for_range(
	uint64_t start,
	uint64_t end,
	const struct vm_pt_shape *shape)
{
	unsigned level;
	unsigned levels;
	uint64_t last_byte;
	uint64_t first_block;
	uint64_t last_block;
	uint64_t total;

	/* An empty range maps nothing. */
	if (end <= start)
		return 0;

	/* Each level needs every block between the one of the first byte and the one of the last. */
	levels = vm_pt_levels_of(shape);
	last_byte = end - 1;
	total = 0;
	for (level = 0;
	     level < levels;
	     level++) {
		first_block = start >> shape->shift[level];
		last_block = last_byte >> shape->shift[level];
		total = vm_logic_add(total, last_block - first_block + 1);
	}

	/* Succeeded: the tables the range needs. */
	return total;
}

/*
 * Counts the tables that adding [start, end) between two neighbours adds.
 *
 * prev is the last byte of the nearest region before the range that holds
 * mappings and next is the first byte of the nearest one after it.  A table
 * that a neighbour already has is not counted, and a table that both
 * neighbours share is taken out once.
 */
uint64_t
vm_pt_add_delta(
	const struct vm_pt_edge *prev,
	uint64_t start,
	uint64_t end,
	const struct vm_pt_edge *next,
	const struct vm_pt_shape *shape)
{
	uint64_t added;

	/* Counts what the range needs that its neighbours do not already have. */
	added = vm_pt_edge_delta(prev, start, end, next, shape);

	/* Succeeded: the tables to charge. */
	return added;
}

/*
 * Counts the tables that removing [start, end) frees.
 *
 * The neighbours are the ones that remain when the range goes, found at
 * this moment.  A number kept from the time the range was added would be
 * wrong whenever a neighbour has come or gone since.
 */
uint64_t
vm_pt_remove_delta(
	const struct vm_pt_edge *prev,
	uint64_t start,
	uint64_t end,
	const struct vm_pt_edge *next,
	const struct vm_pt_shape *shape)
{
	uint64_t freed;

	/* Counts the tables only this range used, with the neighbours of this moment. */
	freed = vm_pt_edge_delta(prev, start, end, next, shape);

	/* Succeeded: the tables to give back. */
	return freed;
}

/*
 * Prices a number of tables in pages of the pinned book.
 *
 * Each table is one page and the HAL's record of it can take one more page
 * in the worst case.
 */
uint64_t
vm_pt_pages_for_tables(
	uint64_t tables)
{
	uint64_t pages;

	/* A table and its record are charged together. */
	pages = vm_logic_mul(tables, VM_PT_PAGES_PER_TABLE);

	/* Succeeded: the pages to charge. */
	return pages;
}

/*
 * Tells whether a region holds mappings in the page tables.
 *
 * A region without any protection has no mapping in the hardware tables, so
 * it needs no table.  A device region maps its pages whatever its
 * protection.
 */
unsigned
vm_pt_region_is_target(
	enum vm_logic_backing backing,
	unsigned prot_none)
{
	/* A device region always maps its pages. */
	if (backing == VM_LOGIC_BACKING_DEVICE)
		return 1;

	/* A region with no protection has no mapping. */
	if (prot_none != 0)
		return 0;

	/* Succeeded: an ordinary region with a protection holds mappings. */
	return 1;
}

/*
 * Gives how many leaf tables the stack window needs.
 *
 * The window must be able to map every live task's stack and the stacks
 * that wait in the cache and in the retire batch.
 */
uint64_t
vm_pt_window_tables(
	uint64_t max_tasks,
	const struct vm_pt_window *window)
{
	uint64_t slots;
	uint64_t tables;

	/* A window that serves no slot per table cannot be sized. */
	if (window->slots_per_table == 0)
		return VM_LOGIC_COUNT_MAX;

	/* Counts the slots that can be in use at once, then the tables that hold them. */
	slots = vm_logic_add(max_tasks, window->extra_slots);
	tables = vm_logic_ceil_div(slots, window->slots_per_table);

	/* Succeeded: the tables the window needs. */
	return tables;
}

/*
 * Gives how many tables the window must add.
 *
 * The window never shrinks, because the HAL keeps its leaf tables for the
 * life of the kernel.
 */
uint64_t
vm_pt_window_tables_to_add(
	uint64_t current_tables,
	uint64_t max_tasks,
	const struct vm_pt_window *window)
{
	uint64_t needed;
	uint64_t to_add;

	/* Compares the tables the largest task count needs with the ones that exist. */
	needed = vm_pt_window_tables(max_tasks, window);
	to_add = vm_logic_sub(needed, current_tables);

	/* Succeeded: the tables to add, 0 when enough exist. */
	return to_add;
}

/*
 * Prices the slabs a pool needs.
 *
 * Reserved records fill whole slabs, so the reservation is rounded up to
 * a slab.  A pool that already has more slabs than that, because a slab is
 * kept while one record of it is alive, is charged for the slabs it has.
 */
uint64_t
vm_commit_meta_charge(
	uint64_t slots,
	uint64_t slabs,
	uint64_t per_slab)
{
	uint64_t reserved_slabs;
	uint64_t charge;

	/* A pool with no record size counts one record to a slab, which is the safe side. */
	if (per_slab == 0)
		per_slab = 1;

	/* Charges whichever is larger: the slabs the reservation needs or the slabs that exist. */
	reserved_slabs = vm_logic_ceil_div(slots, per_slab);
	charge = vm_logic_max(reserved_slabs, slabs);

	/* Succeeded: the pages to charge. */
	return charge;
}

/*
 * Tells whether the slabs that exist are more than the reserved records need.
 *
 * A slab is added only when every slab is full, so this does not happen
 * while the live records stay inside the reservation; it marks a leak.
 */
unsigned
vm_commit_meta_overrun(
	uint64_t slots,
	uint64_t slabs,
	uint64_t per_slab)
{
	uint64_t reserved_slabs;

	/* A pool with no record size counts one record to a slab. */
	if (per_slab == 0)
		per_slab = 1;

	/* Compares the slabs that exist with the slabs the reservation fills. */
	reserved_slabs = vm_logic_ceil_div(slots, per_slab);
	if (slabs > reserved_slabs)
		return 1;

	/* Succeeded: the slabs are within the reservation. */
	return 0;
}

/*
 * Gives the class and the record slots a region reserves.
 *
 * The rows are tried in order and the first that fits decides.  A region
 * whose pages the file system can always take back again keeps its records
 * in the class that the books do not count.
 */
struct vm_region_slots
vm_region_charge(
	const struct vm_region_charge_input *input)
{
	struct vm_region_slots slots;
	uint64_t size_pages;
	uint64_t commit_pages;

	/* Counts the pages of the region and the pages that are charged to the commit. */
	size_pages = vm_logic_ceil_div(input->size, VM_COMMIT_PAGE_SIZE);
	commit_pages = vm_logic_ceil_div(input->commit_size, VM_COMMIT_PAGE_SIZE);

	/* Starts from the row that reserves nothing: the records can all be reclaimed. */
	slots.meta_class = VM_META_CLASS_F;
	slots.page_slots = 0;
	slots.private_slots = 0;

	/* Selects the row of the table that the region belongs to. */
	if (input->backing == VM_LOGIC_BACKING_ANON && input->shared == 0) {
		/* Anonymous private memory: a mapping record and a page record for each charged page. */
		slots.meta_class = VM_META_CLASS_R;
		slots.page_slots = commit_pages;
		slots.private_slots = commit_pages;
	} else if (input->backing == VM_LOGIC_BACKING_ANON) {
		/* Anonymous shared memory: a mapping record for each page of the region. */
		slots.meta_class = VM_META_CLASS_R;
		slots.page_slots = size_pages;
	} else if (input->backing == VM_LOGIC_BACKING_DEVICE) {
		/* Device memory is never reclaimed, so its mapping records stay. */
		slots.meta_class = VM_META_CLASS_R;
		slots.page_slots = size_pages;
	} else if (input->shared == 0 && input->commit_size != 0) {
		/* A writable private file mapping keeps its copied pages, so it owns both records. */
		slots.meta_class = VM_META_CLASS_R;
		slots.page_slots = size_pages;
		slots.private_slots = size_pages;
	} else if (input->snapshot != 0) {
		/* An exec snapshot is pinned, so its mapping records cannot be reclaimed either. */
		slots.meta_class = VM_META_CLASS_R;
		slots.page_slots = size_pages;
	}

	/* Succeeded: the class and the slots. */
	return slots;
}

/*
 * Prices the pin of one page.
 *
 * A pinned page of a private record is the page itself.  When that record
 * lives in a pool that can be reclaimed, the pin also holds a slab of the
 * pool alive, so it is charged one page more and no record is reserved.  An
 * object page likewise holds the slab of its descriptor.  A device page is
 * not RAM.
 */
struct vm_pin_amount
vm_pin_charge(
	enum vm_pin_page_kind kind,
	enum vm_meta_class pool)
{
	struct vm_pin_amount amount;

	/* Starts from a page that costs nothing. */
	amount.pin_pages = 0;
	amount.private_slots = 0;

	/* Selects the price of the kind of page. */
	if (kind == VM_PIN_PAGE_PRIVATE && pool == VM_META_CLASS_R) {
		/* The page and the record that the reservation already holds a slot for. */
		amount.pin_pages = 1;
		amount.private_slots = 1;
	} else if (kind == VM_PIN_PAGE_PRIVATE) {
		/* The page and the slab of the record, which the pin keeps from being returned. */
		amount.pin_pages = 2;
	} else if (kind == VM_PIN_PAGE_OBJECT) {
		/* The page and the slab of its descriptor. */
		amount.pin_pages = 2;
	}

	/* Succeeded: the price of one page. */
	return amount;
}

/*
 * Prices an exec snapshot range in pages of the exec book.
 *
 * The range covers every page it touches, and each page is charged twice:
 * once for the page and once for the slab its descriptor may hold.
 */
uint64_t
vm_exec_charge(
	uint64_t offset,
	uint64_t length)
{
	uint64_t end;
	uint64_t first_page;
	uint64_t last_page;
	uint64_t pages;
	uint64_t charge;

	/* An empty range pins nothing. */
	if (length == 0)
		return 0;

	/* A range that runs past the end of the offset space is charged as far as can be counted. */
	end = vm_logic_add(offset, length);

	/* Counts the pages from the one that holds the first byte to the one that holds the last. */
	first_page = offset / VM_COMMIT_PAGE_SIZE;
	last_page = vm_logic_ceil_div(end, VM_COMMIT_PAGE_SIZE);
	pages = last_page - first_page;
	charge = vm_logic_mul(pages, 2U);

	/* Succeeded: the pages to charge. */
	return charge;
}

/*
 * Prices a kern_malloc of the page path.
 *
 * Inside an I/O token an allocation that fits one page is taken out of the
 * token's budget as one page.  Any other allocation is charged to the
 * kernel as the pages that its size and its header span.
 */
struct vm_kmalloc_charge
vm_kmalloc_charge_pages(
	uint64_t size,
	uint64_t header,
	unsigned in_token)
{
	struct vm_kmalloc_charge charge;
	uint64_t total;

	/* The block the allocator hands out is the request and its header. */
	total = vm_logic_add(size, header);

	/* Charges the book that the allocation falls under. */
	if (in_token != 0 && total <= VM_COMMIT_PAGE_SIZE) {
		/* A small allocation inside a token comes out of its budget as one page. */
		charge.kind = VM_KMALLOC_CHARGE_TOKEN_BUDGET;
		charge.pages = 1;
	} else {
		/* Everything else is charged to the kernel for every page it spans. */
		charge.kind = VM_KMALLOC_CHARGE_KERNEL;
		charge.pages = vm_logic_ceil_div(total, VM_COMMIT_PAGE_SIZE);
	}

	/* Succeeded: the book and the pages. */
	return charge;
}

/*
 * Gives Wmin, the memory kept for anonymous pages and the cache.
 *
 * It is a sixteenth of the RAM and at least 32 MiB, but never more than half
 * of what remains once the reserve is taken.
 */
uint64_t
vm_commit_wmin(
	uint64_t ram_pages,
	uint64_t r0_pages,
	uint64_t rres_pages)
{
	uint64_t wanted;
	uint64_t usable;
	uint64_t wmin;

	/* Takes the larger of a sixteenth of the RAM and the floor of 32 MiB. */
	wanted = vm_logic_max(ram_pages / 16U, VM_COMMIT_MIB_PAGES(32U));

	/* Caps it at half of the memory that the books may hand out. */
	usable = vm_logic_sub(r0_pages, rres_pages);
	wmin = vm_logic_min(wanted, usable / 2U);

	/* Succeeded: Wmin in pages. */
	return wmin;
}

/*
 * Gives T and P, Wmin and the reserve for the superuser.
 *
 * T is what the books may hand out when swap can take the anonymous pages
 * back: the RAM past the reserve, and the swap.  P is what may be pinned,
 * which swap cannot hold, so it is the RAM past the reserve less Wmin.  The
 * reserve for the superuser is a thirty-second of the RAM between 32 MiB
 * and 256 MiB for T, a quarter of that for P, and at most a quarter of the
 * limit it comes out of.
 */
struct vm_commit_limits
vm_commit_limits_from_reserve(
	uint64_t r0_pages,
	uint64_t rres_pages,
	uint64_t swap_pages,
	uint64_t ram_pages)
{
	struct vm_commit_limits limits;
	uint64_t usable;
	uint64_t root_wanted;

	/* Counts the RAM that the books may hand out and the swap on top of it. */
	usable = vm_logic_sub(r0_pages, rres_pages);
	limits.t_limit = vm_logic_sub(vm_logic_add(r0_pages, swap_pages), rres_pages);

	/* Leaves Wmin out of what may be pinned. */
	limits.wmin = vm_commit_wmin(ram_pages, r0_pages, rres_pages);
	limits.p_limit = vm_logic_sub(usable, limits.wmin);

	/* Sets the share of the superuser: a thirty-second of the RAM, kept between 32 and 256 MiB. */
	root_wanted = ram_pages / 32U;
	root_wanted = vm_logic_max(root_wanted, VM_COMMIT_MIB_PAGES(32U));
	root_wanted = vm_logic_min(root_wanted, VM_COMMIT_MIB_PAGES(256U));

	/* Caps it so that a small machine still leaves ordinary users most of the limits. */
	limits.root_t = vm_logic_min(root_wanted, limits.t_limit / 4U);
	limits.root_p = vm_logic_min(limits.root_t / 4U, limits.p_limit / 4U);

	/* Succeeded: the limits. */
	return limits;
}

/*
 * Decides whether adding anon and pinned pages stays inside the limits.
 *
 * The superuser and the kernel may use the whole of T and P.  An ordinary
 * user stops short of them by the reserve.  user_refused (may be NULL) is
 * set when an ordinary user is refused something the superuser would get,
 * which is the case the reserve exists for.
 */
enum vm_commit_check
vm_commit_limit_check(
	enum vm_commit_actor_class actor,
	const struct vm_commit_limits *limits,
	uint64_t anon,
	uint64_t pinned,
	uint64_t add_anon,
	uint64_t add_pinned,
	unsigned *user_refused)
{
	enum vm_commit_check priv_answer;
	enum vm_commit_check user_answer;
	uint64_t user_t_limit;
	uint64_t user_p_limit;

	/* The refusal flag starts clear. */
	if (user_refused != NULL)
		*user_refused = 0;

	/* Asks what the superuser would be told. */
	priv_answer = vm_commit_check_against(limits->t_limit, limits->p_limit, anon, pinned, add_anon, add_pinned);

	/* The superuser and the kernel are held to the full limits only. */
	if (actor == VM_COMMIT_ACTOR_PRIV)
		return priv_answer;

	/* Asks what an ordinary user is told: the limits less the reserve for the superuser. */
	user_t_limit = vm_logic_sub(limits->t_limit, limits->root_t);
	user_p_limit = vm_logic_sub(limits->p_limit, limits->root_p);
	user_answer = vm_commit_check_against(user_t_limit, user_p_limit, anon, pinned, add_anon, add_pinned);

	/* Records a request that only the reserve for the superuser refused. */
	if (user_answer != VM_COMMIT_CHECK_OK && priv_answer == VM_COMMIT_CHECK_OK && user_refused != NULL)
		*user_refused = 1;

	/* Succeeded: the answer for an ordinary user. */
	return user_answer;
}

/*
 * Tells whether the books fit a new T limit.
 *
 * A swap device may be taken away only when what has been handed out still
 * fits in the smaller limit.
 */
unsigned
vm_commit_total_fits(
	uint64_t anon,
	uint64_t pinned,
	uint64_t t_limit)
{
	uint64_t total;

	/* Adds the anonymous reservation to the pinned book. */
	total = vm_logic_add(anon, pinned);
	if (total > t_limit)
		return 0;

	/* Succeeded: the books fit the limit. */
	return 1;
}

/* Adds two counts, stopping at the most a count can reach. */
static uint64_t
vm_logic_add(
	uint64_t left,
	uint64_t right)
{
	/* A sum that would wrap stops at the maximum. */
	if (left > VM_LOGIC_COUNT_MAX - right)
		return VM_LOGIC_COUNT_MAX;

	/* Succeeded: the sum. */
	return left + right;
}

/* Subtracts two counts, stopping at zero. */
static uint64_t
vm_logic_sub(
	uint64_t left,
	uint64_t right)
{
	/* A difference below zero is zero. */
	if (left < right)
		return 0;

	/* Succeeded: the difference. */
	return left - right;
}

/* Multiplies two counts, stopping at the most a count can reach. */
static uint64_t
vm_logic_mul(
	uint64_t left,
	uint64_t right)
{
	/* A product with a zero factor is zero. */
	if (left == 0 || right == 0)
		return 0;

	/* A product that would wrap stops at the maximum. */
	if (left > VM_LOGIC_COUNT_MAX / right)
		return VM_LOGIC_COUNT_MAX;

	/* Succeeded: the product. */
	return left * right;
}

/* Divides and rounds up, so that a partly used unit is charged whole. */
static uint64_t
vm_logic_ceil_div(
	uint64_t value,
	uint64_t divisor)
{
	uint64_t quotient;

	/* A zero divisor cannot be asked; the safe answer is the whole count. */
	if (divisor == 0)
		return value;

	/* Rounds a remainder up by one unit. */
	quotient = value / divisor;
	if (value % divisor != 0)
		quotient++;

	/* Succeeded: the rounded-up quotient. */
	return quotient;
}

/* Gives the larger of two counts. */
static uint64_t
vm_logic_max(
	uint64_t left,
	uint64_t right)
{
	/* Picks the larger. */
	if (left > right)
		return left;

	/* Succeeded: the right count is the larger or equal. */
	return right;
}

/* Gives the smaller of two counts. */
static uint64_t
vm_logic_min(
	uint64_t left,
	uint64_t right)
{
	/* Picks the smaller. */
	if (left < right)
		return left;

	/* Succeeded: the right count is the smaller or equal. */
	return right;
}

/* Gives the number of levels of a shape, never more than the arrays hold. */
static unsigned
vm_pt_levels_of(
	const struct vm_pt_shape *shape)
{
	/* A shape cannot name more levels than it stores shifts for. */
	if (shape->levels > VM_PT_LEVELS_MAX)
		return VM_PT_LEVELS_MAX;

	/* Succeeded: the levels. */
	return shape->levels;
}

/*
 * Counts the blocks of [start, end) that no neighbour already occupies.
 *
 * At each level the range needs every block from the one of its first byte
 * to the one of its last byte.  A neighbour occupies the block of its edge
 * byte; the block is left out when it lies in the range.  When both
 * neighbours occupy the same block it is left out once, not twice.
 */
static uint64_t
vm_pt_edge_delta(
	const struct vm_pt_edge *prev,
	uint64_t start,
	uint64_t end,
	const struct vm_pt_edge *next,
	const struct vm_pt_shape *shape)
{
	unsigned level;
	unsigned levels;
	unsigned prev_inside;
	unsigned next_inside;
	uint64_t last_byte;
	uint64_t first_block;
	uint64_t last_block;
	uint64_t prev_block;
	uint64_t next_block;
	uint64_t needed;
	uint64_t shared;
	uint64_t total;

	/* An empty range changes nothing. */
	if (end <= start)
		return 0;

	/* Counts each level in turn. */
	levels = vm_pt_levels_of(shape);
	last_byte = end - 1;
	total = 0;
	for (level = 0;
	     level < levels;
	     level++) {
		first_block = start >> shape->shift[level];
		last_block = last_byte >> shape->shift[level];
		needed = last_block - first_block + 1;

		/* Finds whether the previous region's last byte lies in a block of the range. */
		prev_inside = 0;
		prev_block = 0;
		if (prev != NULL && prev->present != 0) {
			prev_block = prev->address >> shape->shift[level];
			if (prev_block >= first_block && prev_block <= last_block)
				prev_inside = 1;
		}

		/* Finds whether the next region's first byte lies in a block of the range. */
		next_inside = 0;
		next_block = 0;
		if (next != NULL && next->present != 0) {
			next_block = next->address >> shape->shift[level];
			if (next_block >= first_block && next_block <= last_block)
				next_inside = 1;
		}

		/* Leaves out the blocks the neighbours hold, counting a block that both hold once. */
		shared = (uint64_t)prev_inside + (uint64_t)next_inside;
		if (prev_inside != 0 && next_inside != 0 && prev_block == next_block)
			shared = 1;

		total = vm_logic_add(total, needed - shared);
	}

	/* Succeeded: the tables of the range that the neighbours do not have. */
	return total;
}

/*
 * Checks one pair of limits.
 *
 * The total of the anonymous reservation and the pinned book must fit T.
 * The pinned book must fit P, which is asked only when pages are pinned: a
 * request that pins nothing must not be refused because pinned pages had
 * already used the part of P that a user may not reach.
 */
static enum vm_commit_check
vm_commit_check_against(
	uint64_t t_limit,
	uint64_t p_limit,
	uint64_t anon,
	uint64_t pinned,
	uint64_t add_anon,
	uint64_t add_pinned)
{
	uint64_t total;
	uint64_t pinned_after;

	/* A request that adds nothing is always allowed. */
	if (add_anon == 0 && add_pinned == 0)
		return VM_COMMIT_CHECK_OK;

	/* Refuses a request that takes the total past T. */
	total = vm_logic_add(vm_logic_add(anon, pinned), vm_logic_add(add_anon, add_pinned));
	if (total > t_limit)
		return VM_COMMIT_CHECK_OVER_T;

	/* Refuses a request that pins past P. */
	pinned_after = vm_logic_add(pinned, add_pinned);
	if (add_pinned != 0 && pinned_after > p_limit)
		return VM_COMMIT_CHECK_OVER_P;

	/* Succeeded: the request fits both limits. */
	return VM_COMMIT_CHECK_OK;
}
