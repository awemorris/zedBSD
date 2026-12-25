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

#include <uapi/errno.h>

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
static void vm_io_token_reset(struct vm_io_token_state *token);
static int vm_io_token_release_check(struct vm_io_token_state *token);
static uint64_t vm_io_bitmap_take(uint64_t *bitmap, uint64_t count);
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
 * A block taken from the arena of an I/O token is not charged: the arena
 * was charged to the kernel book when it was set aside.  Any other block,
 * of any size, is charged to the kernel book for every page that its size
 * and its header span.
 */
struct vm_kmalloc_charge
vm_kmalloc_charge_pages(
	uint64_t size,
	uint64_t header,
	unsigned from_arena)
{
	struct vm_kmalloc_charge charge;
	uint64_t total;

	/* A block of the arena is already paid for. */
	if (from_arena != 0) {
		charge.kind = VM_KMALLOC_CHARGE_ARENA;
		charge.pages = 0;
		return charge;
	}

	/* The block the allocator hands out is the request and its header. */
	total = vm_logic_add(size, header);

	/* Charges the kernel book for every page the block spans. */
	charge.kind = VM_KMALLOC_CHARGE_KERNEL;
	charge.pages = vm_logic_ceil_div(total, VM_COMMIT_PAGE_SIZE);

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
 * Gives T and P, Wmin, the reserve for the superuser and the kernel's share.
 *
 * T is what the books may hand out when swap can take the anonymous pages
 * back: the RAM past the reserve, and the swap.  P is what may be pinned,
 * which swap cannot hold, so it is the RAM past the reserve less Wmin.  The
 * reserve for the superuser is a thirty-second of the RAM between 32 MiB
 * and 256 MiB for T, a quarter of that for P, and at most a quarter of the
 * limit it comes out of.  The kernel's share of T is a sixty-fourth of the
 * RAM between 16 and 64 MiB, at most an eighth of T.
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
	uint64_t share_wanted;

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

	/* Sets the kernel's share: a sixty-fourth of the RAM, kept between 16 and 64 MiB. */
	share_wanted = ram_pages / 64U;
	share_wanted = vm_logic_max(share_wanted, VM_COMMIT_MIB_PAGES(16U));
	share_wanted = vm_logic_min(share_wanted, VM_COMMIT_MIB_PAGES(64U));

	/* Caps it at an eighth of T, so that a small machine still gives its users most of it. */
	limits.kernel_share = vm_logic_min(share_wanted, limits.t_limit / 8U);

	/* Succeeded: the limits. */
	return limits;
}

/*
 * Gives the kernel's share that a pin of this many pages must leave free.
 *
 * A pin of up to VM_COMMIT_SMALL_PIN_PAGES draws on the share.  A larger one
 * is held to the line of user memory, so that the big objects of one process
 * do not use up what the small allocations of others need.
 */
uint64_t
vm_commit_pin_share(
	const struct vm_commit_limits *limits,
	uint64_t pages)
{
	/* A small pin leaves nothing of the share. */
	if (pages <= VM_COMMIT_SMALL_PIN_PAGES)
		return 0;

	/* Succeeded: a large one leaves the whole share. */
	return limits->kernel_share;
}

/*
 * Decides whether adding anon and pinned pages stays inside the limits.
 *
 * The superuser and the kernel may use the whole of T and P.  An ordinary
 * user stops short of them by the reserve.  A user's request that reserves
 * anonymous memory stops the kernel's share further short of T; one that
 * only pins leaves share of it, which vm_commit_pin_share() gives.
 * user_refused (may be NULL) is set when an ordinary user is refused
 * something the superuser would get, which is the case the reserve exists
 * for.
 */
enum vm_commit_check
vm_commit_limit_check(
	enum vm_commit_actor_class actor,
	const struct vm_commit_limits *limits,
	uint64_t anon,
	uint64_t pinned,
	uint64_t add_anon,
	uint64_t add_pinned,
	uint64_t share,
	unsigned *user_refused)
{
	enum vm_commit_check priv_answer;
	enum vm_commit_check user_answer;
	uint64_t user_share;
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

	/* Anonymous memory always leaves the whole of the kernel's share. */
	user_share = share;
	if (add_anon > 0)
		user_share = limits->kernel_share;

	/* Asks what an ordinary user is told: the limits less the reserve for the superuser, and T less the share too. */
	user_t_limit = vm_logic_sub(vm_logic_sub(limits->t_limit, limits->root_t), user_share);
	user_p_limit = vm_logic_sub(limits->p_limit, limits->root_p);
	user_answer = vm_commit_check_against(user_t_limit, user_p_limit, anon, pinned, add_anon, add_pinned);

	/* Records a request that only the reserve for the superuser refused. */
	if (user_answer != VM_COMMIT_CHECK_OK && priv_answer == VM_COMMIT_CHECK_OK && user_refused != NULL)
		*user_refused = 1;

	/* Succeeded: the answer for an ordinary user. */
	return user_answer;
}

/*
 * Gives what an ordinary user may still take of a limit.
 *
 * The limit less the part kept for the superuser and less what is already
 * held (the anonymous reservation and the pinned memory).  The superuser
 * goes on into the reserve, so the books may be past this, and the answer
 * then stops at zero.
 */
uint64_t
vm_commit_available_pages(
	uint64_t limit,
	uint64_t root_reserve,
	uint64_t anon,
	uint64_t pinned)
{
	uint64_t taken;

	/* Adds what is held and what is kept for the superuser. */
	taken = vm_logic_add(vm_logic_add(anon, pinned), root_reserve);

	/* Succeeded: what is left, and not below zero. */
	return vm_logic_sub(limit, taken);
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

/*
 * Gives the reserve that the old free_min kept.
 *
 * A 512th of the RAM, and no less than 256 pages.
 */
uint64_t
vm_free_min_old(
	uint64_t ram_pages)
{
	uint64_t share;

	/* Takes the share, with a floor for a small machine. */
	share = ram_pages / VM_FREE_MIN_OLD_SHARE;

	/* Succeeded: the larger of the share and the floor. */
	return vm_logic_max(share, VM_FREE_MIN_OLD_FLOOR_PAGES);
}

/*
 * Gives the size of the memory of a kind of token.
 *
 * A fault or read (F) needs no large block and 16 small pages; a write (W),
 * which includes the page-out worker's own, needs one large block for the
 * file system's block map and 16 small pages; a journal commit (WJ) needs
 * two large blocks and 32 small pages; the spare for a write that goes
 * through the file (WF) needs two large blocks and 16 small pages.  The
 * budget below the floor is the lines of three levels of indirect blocks,
 * and a write adds one frame of tmpfs.
 */
struct vm_io_token_shape
vm_io_token_shape_for(
	enum vm_io_token_kind kind)
{
	struct vm_io_token_shape shape;

	/* Starts with the fault and read token. */
	shape.large_slots = 0;
	shape.small_pages = 16U;
	shape.budget = VM_IO_BUDGET_LINES_PAGES;

	/* A write holds one block map block and one more frame; the journal holds two blocks and twice the small pages. */
	if (kind == VM_IO_TOKEN_W || kind == VM_IO_TOKEN_W_PAGEOUT) {
		shape.large_slots = 1;
		shape.budget = VM_IO_BUDGET_LINES_PAGES + VM_IO_BUDGET_TMPFS_PAGES;
	} else if (kind == VM_IO_TOKEN_WJ) {
		shape.large_slots = 2;
		shape.small_pages = 32U;
	} else if (kind == VM_IO_TOKEN_WF) {
		shape.large_slots = 2;
	}

	/* Succeeded: the shape. */
	return shape;
}

/*
 * Gives how many tokens of each kind a machine has.
 *
 * Faults and reads get two per CPU and two more.  Writes get four: one for
 * the page-out worker, one for the journal and two shared; a small-memory
 * build has three, with one shared.  There is one WF token in any build; it
 * is not one of the writes.
 */
struct vm_io_token_counts
vm_io_token_counts_for(
	uint64_t cpus,
	unsigned small_memory)
{
	struct vm_io_token_counts counts;

	/* Counts for the usual build. */
	counts.f = vm_logic_add(vm_logic_mul(cpus, 2U), 2U);
	counts.w = 4U;
	counts.wf = 1U;

	/* A small-memory build keeps the smallest set that can make progress. */
	if (small_memory != 0) {
		counts.f = 2U;
		counts.w = 3U;
	}

	/* Succeeded: the counts. */
	return counts;
}

/*
 * Gives the pages of the arena of one token.
 *
 * The large blocks of smax pages each, and the small pages.
 */
uint64_t
vm_io_arena_pages(
	const struct vm_io_token_shape *shape,
	uint64_t smax_pages)
{
	uint64_t large;

	/* Sums the large blocks and the small pages. */
	large = vm_logic_mul(shape->large_slots, smax_pages);

	/* Succeeded: the pages. */
	return vm_logic_add(large, shape->small_pages);
}

/*
 * Gives the arena, the budget below the floor, the two floors and the reserve.
 *
 * Every token but the journal's one is counted by its kind: all the F
 * tokens, the W tokens other than the journal's, the journal's own and the
 * WF tokens.  A build with one W token (the smallest one) has the journal and
 * the writes share it, counted once with the larger arena and the larger
 * budget of the two.  Rline is the budgets of all the tokens added; the kernel floor Lk is Rline and what the HAL may
 * hold, the gap above it is half of Lk or 1 MiB, and the frame floor is the
 * larger of the old free_min and Lk and the gap.  The reserve Rres is that
 * floor, what the HAL may hold and one page.
 */
struct vm_floors
vm_commit_limits_compute(
	const struct vm_floor_input *input)
{
	struct vm_floors floors;
	uint64_t other_w;
	uint64_t arena_f;
	uint64_t arena_w;
	uint64_t arena_wj;
	uint64_t arena_wf;
	uint64_t line_f;
	uint64_t line_w;
	uint64_t line_wj;
	uint64_t line_wf;

	/* The journal has a token of its own, so one W token is not of the shared shape. */
	other_w = vm_logic_sub(input->token_w, 1U);

	/* Sums the arena of every token. */
	arena_f = vm_logic_mul(input->token_f, vm_io_arena_pages(&input->shape_f, input->smax_pages));
	arena_w = vm_logic_mul(other_w, vm_io_arena_pages(&input->shape_w, input->smax_pages));
	arena_wj = vm_io_arena_pages(&input->shape_wj, input->smax_pages);

	/* With one W token only, the journal and the writes share it: it has the larger arena of the two shapes and no token of the journal's own. */
	if (input->token_w == 1U) {
		arena_w = vm_logic_max(vm_io_arena_pages(&input->shape_w, input->smax_pages), arena_wj);
		arena_wj = 0;
	}
	arena_wf = vm_logic_mul(input->token_wf, vm_io_arena_pages(&input->shape_wf, input->smax_pages));
	floors.arena_pages = vm_logic_add(vm_logic_add(arena_f, arena_w), vm_logic_add(arena_wj, arena_wf));

	/* Sums the budget below the floor of every token. */
	line_f = vm_logic_mul(input->token_f, input->shape_f.budget);
	line_w = vm_logic_mul(other_w, input->shape_w.budget);
	line_wj = input->shape_wj.budget;
	line_wf = vm_logic_mul(input->token_wf, input->shape_wf.budget);

	/* The shared token has the larger budget of the two shapes. */
	if (input->token_w == 1U) {
		line_w = vm_logic_max(input->shape_w.budget, input->shape_wj.budget);
		line_wj = 0;
	}
	floors.rline = vm_logic_add(vm_logic_add(line_f, line_w), vm_logic_add(line_wj, line_wf));

	/* The HAL may hold a few pages for each CPU outside the kernel's calls. */
	floors.rhal0 = vm_logic_mul(input->cpus, VM_FLOOR_HAL_PAGES_PER_CPU);

	/* The floors: the kernel's, the gap above it, and the frame floor. */
	floors.lk = vm_logic_add(floors.rline, floors.rhal0);
	floors.delta_k = vm_logic_max(floors.lk / 2U, VM_FLOOR_GAP_MIN_PAGES);
	floors.lf = vm_logic_max(input->free_min_old, vm_logic_add(floors.lk, floors.delta_k));

	/* The reserve that the books leave out of what they hand out. */
	floors.rres = vm_logic_add(vm_logic_add(floors.lf, floors.rhal0), 1U);

	/* Succeeded: the floors. */
	return floors;
}

/*
 * Fills the floor input for a machine.
 */
struct vm_floor_input
vm_floor_input_for(
	uint64_t cpus,
	uint64_t ram_pages,
	unsigned small_memory)
{
	struct vm_floor_input input;
	struct vm_io_token_counts counts;

	/* Takes the token counts and shapes of the machine. */
	counts = vm_io_token_counts_for(cpus, small_memory);
	input.token_f = counts.f;
	input.token_w = counts.w;
	input.token_wf = counts.wf;
	input.cpus = cpus;
	input.free_min_old = vm_free_min_old(ram_pages);
	input.smax_pages = VM_IO_SMAX_PAGES;
	input.shape_f = vm_io_token_shape_for(VM_IO_TOKEN_F);
	input.shape_w = vm_io_token_shape_for(VM_IO_TOKEN_W);
	input.shape_wj = vm_io_token_shape_for(VM_IO_TOKEN_WJ);
	input.shape_wf = vm_io_token_shape_for(VM_IO_TOKEN_WF);

	/* Succeeded: the input. */
	return input;
}

/*
 * Gives the pages a fork must have taken before it maps a run.
 *
 * A mapped page may need a table at every level and a record for each, two
 * pages per level; but a run never needs more than two pages for each table
 * it touches, so the smaller of the two is taken.
 */
uint64_t
vm_fork_prealloc_pages(
	uint64_t run_start,
	uint64_t run_end,
	const struct vm_pt_shape *shape)
{
	uint64_t pages;
	uint64_t per_page;
	uint64_t by_pages;
	uint64_t by_tables;

	/* An empty run maps nothing. */
	if (run_end <= run_start)
		return 0;

	/* Counts the pages of the run and what they could need if no table were shared. */
	pages = vm_logic_sub(vm_logic_ceil_div(run_end, VM_COMMIT_PAGE_SIZE), run_start / VM_COMMIT_PAGE_SIZE);
	per_page = vm_logic_mul(VM_PT_PAGES_PER_TABLE, vm_pt_levels_of(shape));
	by_pages = vm_logic_mul(pages, per_page);

	/* Counts what the tables of the run need. */
	by_tables = vm_pt_pages_for_tables(vm_pt_tables_for_range(run_start, run_end, shape));

	/* Succeeded: the smaller of the two. */
	return vm_logic_min(by_pages, by_tables);
}

/*
 * Adds pages to a kind of the pinned book.
 */
void
vm_pinned_add(
	struct vm_pinned_book *book,
	enum vm_pinned_kind kind,
	uint64_t pages)
{
	/* A kind that does not exist has no book. */
	if ((unsigned)kind >= (unsigned)VM_PINNED_KIND_COUNT)
		return;

	/* Adds, stopping at the maximum. */
	book->kind[kind] = vm_logic_add(book->kind[kind], pages);
}

/*
 * Takes pages from a kind of the pinned book.
 *
 * Giving back more than a kind holds is a mistake in the caller's own
 * accounting; the book is left as it was and the caller must stop.
 */
int
vm_pinned_sub(
	struct vm_pinned_book *book,
	enum vm_pinned_kind kind,
	uint64_t pages)
{
	/* A kind that does not exist has no pages to give back. */
	if ((unsigned)kind >= (unsigned)VM_PINNED_KIND_COUNT)
		return -1;

	/* The kind may not go below zero. */
	if (pages > book->kind[kind])
		return -1;

	/* Takes the pages. */
	book->kind[kind] -= pages;

	/* Succeeded: the pages are back. */
	return 0;
}

/*
 * Gives the sum of the kinds.
 */
uint64_t
vm_pinned_total(
	const struct vm_pinned_book *book)
{
	unsigned index;
	uint64_t total;

	/* Sums, stopping at the maximum. */
	total = 0;
	for (index = 0;
	     index < (unsigned)VM_PINNED_KIND_COUNT;
	     index++)
		total = vm_logic_add(total, book->kind[index]);

	/* Succeeded: the pinned total. */
	return total;
}

/*
 * Adds pages to a kind if the limits allow.
 */
enum vm_commit_check
vm_pinned_try_add(
	struct vm_pinned_book *book,
	enum vm_pinned_kind kind,
	uint64_t pages,
	enum vm_commit_actor_class actor,
	const struct vm_commit_limits *limits,
	uint64_t anon,
	unsigned *user_refused)
{
	enum vm_commit_check answer;

	/* Asks the limits with the total that is pinned now. */
	answer = vm_commit_limit_check(actor, limits, anon, vm_pinned_total(book), 0, pages, vm_commit_pin_share(limits, pages), user_refused);

	/* Pins only when the limits allow it. */
	if (answer == VM_COMMIT_CHECK_OK)
		vm_pinned_add(book, kind, pages);

	/* Succeeded: the answer of the check. */
	return answer;
}

/*
 * Sorts a block by the arena slot it needs.
 *
 * A block of one page (with its header) takes a small page; one of two
 * pages up to smax takes a large slot; a larger one does not fit the arena.
 */
enum vm_io_arena_class
vm_io_arena_class_for(
	uint64_t size,
	uint64_t header,
	uint64_t smax_pages)
{
	uint64_t pages;

	/* Counts the pages of the block with its header. */
	pages = vm_logic_ceil_div(vm_logic_add(size, header), VM_COMMIT_PAGE_SIZE);

	/* Picks the class. */
	if (pages <= 1U)
		return VM_IO_ARENA_SMALL;
	if (pages > smax_pages)
		return VM_IO_ARENA_TOO_BIG;

	/* Succeeded: a large slot. */
	return VM_IO_ARENA_LARGE;
}

/*
 * Gives the page where a slot of the arena starts.
 *
 * The arena is the large slots, of smax pages each, and then the small
 * pages.  Slots are numbered the same way: the large ones first.  A slot
 * that does not exist gives UINT64_MAX.
 */
uint64_t
vm_io_arena_slot_page(
	const struct vm_io_token_shape *shape,
	uint64_t smax_pages,
	uint64_t slot)
{
	/* A large slot starts at a multiple of smax. */
	if (slot < shape->large_slots)
		return vm_logic_mul(slot, smax_pages);

	/* A small page comes after all the large slots. */
	if (slot - shape->large_slots < shape->small_pages)
		return vm_logic_add(vm_logic_mul(shape->large_slots, smax_pages), slot - shape->large_slots);

	/* Succeeded: there is no such slot. */
	return UINT64_MAX;
}

/*
 * Starts a token in the free state.
 *
 * The arena bitmaps hold at most 64 slots of each class; a larger shape is
 * cut to that.
 */
void
vm_io_token_init(
	struct vm_io_token_state *token,
	const struct vm_io_token_shape *shape)
{
	/* Takes the shape, with the counts that a bitmap can hold. */
	token->shape = *shape;
	if (token->shape.large_slots > 64U)
		token->shape.large_slots = 64U;
	if (token->shape.small_pages > 64U)
		token->shape.small_pages = 64U;

	/* Starts free. */
	vm_io_token_reset(token);
}

/*
 * Tells whether a kind of token is only taken without waiting.
 *
 * The WF token is a spare that a write which could not get memory tries
 * for; whoever finds it busy goes on by another way and never waits for it.
 */
unsigned
vm_io_token_kind_try_only(
	enum vm_io_token_kind kind)
{
	/* The spare is the one kind nobody waits for. */
	if (kind == VM_IO_TOKEN_WF)
		return 1;

	/* Succeeded: the others may be waited for. */
	return 0;
}

/*
 * Hands a free token to a holder.
 *
 * It never waits: a token that is not free is refused.
 */
int
vm_io_token_take(
	struct vm_io_token_state *token)
{
	/* Only a free token can be taken. */
	if (token->state != VM_IO_TOKEN_STATE_FREE)
		return -1;

	/* The holder has it once. */
	token->state = VM_IO_TOKEN_STATE_IN_USE;
	token->nest = 1;

	/* Succeeded: the token is held. */
	return 0;
}

/*
 * Counts a nested get by the holder.
 */
int
vm_io_token_nest(
	struct vm_io_token_state *token)
{
	/* Only the holder of a token in use can nest. */
	if (token->state != VM_IO_TOKEN_STATE_IN_USE)
		return -1;

	/* Counts one more. */
	token->nest = vm_logic_add(token->nest, 1U);

	/* Succeeded: nested. */
	return 0;
}

/*
 * Undoes one get.
 *
 * The last get frees the token when no block of its arena and no reference
 * is alive; otherwise the token drains and the last of them frees it.
 */
int
vm_io_token_put(
	struct vm_io_token_state *token)
{
	/* A put with no get is a mistake of the caller. */
	if (token->state != VM_IO_TOKEN_STATE_IN_USE || token->nest == 0)
		return VM_IO_TOKEN_ERROR;

	/* An outer get remains. */
	token->nest--;
	if (token->nest != 0)
		return VM_IO_TOKEN_STILL;

	/* Frees the token, or leaves it to drain. */
	token->state = VM_IO_TOKEN_STATE_DRAINING;
	if (vm_io_token_release_check(token) != 0)
		return VM_IO_TOKEN_FREED;

	/* Succeeded: the holder is gone and something still uses the token. */
	return VM_IO_TOKEN_DRAINING;
}

/*
 * Takes a reference for a queued request.
 */
int
vm_io_token_ref(
	struct vm_io_token_state *token)
{
	/* A free token cannot be referred to. */
	if (token->state == VM_IO_TOKEN_STATE_FREE)
		return VM_IO_TOKEN_ERROR;

	/* Counts the reference. */
	token->refs = vm_logic_add(token->refs, 1U);

	/* Succeeded: the token is kept. */
	return VM_IO_TOKEN_STILL;
}

/*
 * Drops a reference; the last one of a draining token frees it.
 */
int
vm_io_token_unref(
	struct vm_io_token_state *token)
{
	/* A reference that was never taken is a mistake of the caller. */
	if (token->refs == 0)
		return VM_IO_TOKEN_ERROR;

	/* Drops it, and frees the token if that was the last thing that kept it. */
	token->refs--;
	if (token->state == VM_IO_TOKEN_STATE_DRAINING && vm_io_token_release_check(token) != 0)
		return VM_IO_TOKEN_FREED;

	/* Succeeded: still in use or draining. */
	return VM_IO_TOKEN_STILL;
}

/*
 * Lets another thread work for a request that holds a reference.
 */
int
vm_io_token_adopt(
	struct vm_io_token_state *token)
{
	/* A thread may only take over a token that a request still refers to. */
	if (token->state == VM_IO_TOKEN_STATE_FREE || token->refs == 0)
		return -1;

	/* Counts the borrower. */
	token->borrowers = vm_logic_add(token->borrowers, 1U);

	/* Succeeded: adopted. */
	return 0;
}

/*
 * Ends an adoption.
 */
int
vm_io_token_unadopt(
	struct vm_io_token_state *token)
{
	/* An adoption that was never made is a mistake of the caller. */
	if (token->borrowers == 0)
		return -1;

	/* Drops the borrower. */
	token->borrowers--;

	/* Succeeded: ended. */
	return 0;
}

/*
 * Takes a slot of the arena for a block of the given class.
 *
 * A small block takes a free small page, a large one a free large slot; a
 * block that is too big, or a class with no free slot, is refused and the
 * caller charges the kernel book instead.  A small block that finds every
 * small page used takes a free large slot, which is a large slot again when
 * it is given back; a large block never takes a small page, as the small
 * pages do not touch.  The number of the slot is that of
 * vm_io_arena_slot_page().
 */
enum vm_io_alloc_result
vm_io_token_alloc(
	struct vm_io_token_state *token,
	enum vm_io_arena_class block,
	uint64_t *slot)
{
	uint64_t index;

	/* A token that nobody holds has no arena to give. */
	if (token->state == VM_IO_TOKEN_STATE_FREE)
		return VM_IO_ALLOC_NOT_HELD;

	/* A block that is too big for a slot never fits. */
	if (block == VM_IO_ARENA_TOO_BIG)
		return VM_IO_ALLOC_TOO_BIG;

	/* Takes the lowest free slot of the class. */
	if (block == VM_IO_ARENA_LARGE) {
		index = vm_io_bitmap_take(&token->large_used, token->shape.large_slots);
		if (index == UINT64_MAX)
			return VM_IO_ALLOC_NO_SLOT;
		*slot = index;
	} else {
		index = vm_io_bitmap_take(&token->small_used, token->shape.small_pages);
		if (index != UINT64_MAX) {
			*slot = token->shape.large_slots + index;
		} else {
			/* No small page is free: a free large slot serves a block of one page. */
			index = vm_io_bitmap_take(&token->large_used, token->shape.large_slots);
			if (index == UINT64_MAX)
				return VM_IO_ALLOC_NO_SLOT;
			*slot = index;
		}
	}

	/* Counts the block. */
	token->live = vm_logic_add(token->live, 1U);

	/* Succeeded: the slot is the caller's. */
	return VM_IO_ALLOC_OK;
}

/*
 * Gives a slot back.
 *
 * It does not matter which thread gives it back or whether the token is in
 * use or draining; the last claim on a draining token frees it.
 */
int
vm_io_token_free_slot(
	struct vm_io_token_state *token,
	uint64_t slot)
{
	uint64_t mask;

	/* Clears the bit of the slot, which must be set. */
	if (slot < token->shape.large_slots) {
		mask = 1ULL << slot;
		if ((token->large_used & mask) == 0)
			return VM_IO_TOKEN_ERROR;
		token->large_used &= ~mask;
	} else if (slot - token->shape.large_slots < token->shape.small_pages) {
		mask = 1ULL << (slot - token->shape.large_slots);
		if ((token->small_used & mask) == 0)
			return VM_IO_TOKEN_ERROR;
		token->small_used &= ~mask;
	} else {
		return VM_IO_TOKEN_ERROR;
	}
	token->live--;

	/* Frees the token if that was the last thing that kept a draining one. */
	if (token->state == VM_IO_TOKEN_STATE_DRAINING && vm_io_token_release_check(token) != 0)
		return VM_IO_TOKEN_FREED;

	/* Succeeded: the slot is free. */
	return VM_IO_TOKEN_STILL;
}

/*
 * Takes pages of the budget below the floor.
 */
int
vm_io_token_charge(
	struct vm_io_token_state *token,
	uint64_t pages)
{
	/* A token that nobody holds has no budget. */
	if (token->state == VM_IO_TOKEN_STATE_FREE)
		return EINVAL;

	/* The budget may not be exceeded. */
	if (vm_logic_add(token->budget_used, pages) > token->shape.budget)
		return ENOSPC;

	/* Takes the pages. */
	token->budget_used += pages;

	/* Succeeded: charged. */
	return 0;
}

/*
 * Gives pages of the budget back.
 */
int
vm_io_token_uncharge(
	struct vm_io_token_state *token,
	uint64_t pages)
{
	/* More cannot be given back than was taken. */
	if (pages > token->budget_used)
		return EINVAL;

	/* Gives the pages back. */
	token->budget_used -= pages;

	/* Succeeded: uncharged. */
	return 0;
}

/*
 * Tells whether pages of the cache may sit below the floor.
 *
 * All the lines below the floor, those of live tokens and those left in
 * the cache, and the frames of tmpfs that were taken below the floor and
 * not yet freed (floor_debt), stay within Rline together.
 */
unsigned
vm_line_below_allowed(
	uint64_t lines_below,
	uint64_t floor_debt,
	uint64_t pages,
	uint64_t rline)
{
	uint64_t owed;

	/* The total after the new pages may reach Rline but not pass it. */
	owed = vm_logic_add(vm_logic_add(lines_below, floor_debt), pages);
	if (owed > rline)
		return 0;

	/* Succeeded: allowed. */
	return 1;
}

/*
 * Tells whether a frame of tmpfs may be taken below the floor.
 *
 * The frame is one more page below the floor, so the bound of the lines
 * holds for it.  A second bound keeps the budget of one token free: the
 * frames owed and this one, and the most a token holds, stay within Rline,
 * so a token can always take its lines.
 */
unsigned
vm_tmpfs_below_allowed(
	uint64_t lines_below,
	uint64_t floor_debt,
	uint64_t rline)
{
	uint64_t need;

	/* The frame is a page below the floor like a line. */
	if (vm_line_below_allowed(lines_below, floor_debt, 1U, rline) == 0)
		return 0;

	/* The frames owed and this one must leave the budget of a token in Rline; an Rline too small for a token leaves no room. */
	if (rline < VM_IO_BUDGET_MAX_PAGES + 1U)
		return 0;
	need = vm_logic_add(floor_debt, 1U);
	if (need > rline - VM_IO_BUDGET_MAX_PAGES)
		return 0;

	/* Succeeded: allowed. */
	return 1;
}

/*
 * Tells whether the lines below the floor are past half of what is allowed.
 */
unsigned
vm_line_below_pressure(
	uint64_t lines_below,
	uint64_t rline)
{
	/* Past half of Rline the page-out should return the clean ones. */
	if (lines_below > rline / 2U)
		return 1;

	/* Succeeded: no pressure. */
	return 0;
}

/*
 * Starts a book with the first exact reading.
 */
void
vm_phys_book_init(
	struct vm_phys_book *book,
	uint64_t free_pages)
{
	/* Nothing is taken or claimed yet. */
	book->snapshot = free_pages;
	book->base = 0;
	book->taken = 0;
	book->inflight = 0;
	book->sequence = 0;
}

/*
 * Claims pages for an allocation that is about to run.
 */
void
vm_phys_book_claim(
	struct vm_phys_book *book,
	uint64_t pages)
{
	/* Concurrent allocations see each other's claims. */
	book->inflight = vm_logic_add(book->inflight, pages);
}

/*
 * Gives the free pages the book believes there are.
 *
 * The last exact reading, less the pages settled since it was read, less
 * the pages claimed and not yet settled.  A claim not yet settled may be
 * counted twice by a reading made in its midst; that only makes the book
 * more careful.
 */
uint64_t
vm_phys_book_estimate(
	const struct vm_phys_book *book)
{
	uint64_t settled;
	uint64_t after_settled;

	/* The pages settled since the reading. */
	settled = vm_logic_sub(book->taken, book->base);

	/* Takes them and the claims from the reading. */
	after_settled = vm_logic_sub(book->snapshot, settled);

	/* Succeeded: the estimate. */
	return vm_logic_sub(after_settled, book->inflight);
}

/*
 * Tells whether the estimate leaves at least the floor.
 */
unsigned
vm_phys_book_enough(
	const struct vm_phys_book *book,
	uint64_t floor)
{
	/* The claim is already counted, so the estimate itself is compared. */
	if (vm_phys_book_estimate(book) >= floor)
		return 1;

	/* Succeeded: not enough. */
	return 0;
}

/*
 * Ends a claim that was taken: the pages are now allocated.
 */
void
vm_phys_book_settle(
	struct vm_phys_book *book,
	uint64_t pages)
{
	/* The pages move from claimed to taken. */
	book->inflight = vm_logic_sub(book->inflight, pages);
	book->taken = vm_logic_add(book->taken, pages);
}

/*
 * Ends a claim that was not used.
 */
void
vm_phys_book_cancel(
	struct vm_phys_book *book,
	uint64_t pages)
{
	/* The pages go back; nothing was taken. */
	book->inflight = vm_logic_sub(book->inflight, pages);
}

/*
 * Gives the count of taken pages to remember before an exact reading.
 *
 * A page that settles after this count and before the reading is stored may
 * or may not be in the reading; keeping the count of the moment before the
 * reading means such a page is subtracted again (the safe side), never
 * missed.
 */
uint64_t
vm_phys_book_refresh_start(
	const struct vm_phys_book *book)
{
	/* Succeeded: the count. */
	return book->taken;
}

/*
 * Opens a write of the pair (snapshot, base).
 */
void
vm_phys_book_write_begin(
	struct vm_phys_book *book)
{
	/* An odd number tells a reader that the pair is being written. */
	book->sequence = vm_logic_add(book->sequence, 1U);
}

/*
 * Stores an exact reading.
 *
 * Another thread may have stored a newer reading while this one was made.
 * A reading whose count of taken pages is older is dropped.  Of two
 * readings taken at the same count the later one stays: a release does not
 * move the count of taken pages, so the later reading is the one that has
 * seen the pages freed meanwhile, and both are under-estimates of the free
 * memory in the same way.
 */
void
vm_phys_book_write_set(
	struct vm_phys_book *book,
	uint64_t taken_at_read,
	uint64_t exact_free)
{
	/* Keeps the newer pair; a reading at the same count replaces the one there. */
	if (taken_at_read >= book->base) {
		book->snapshot = exact_free;
		book->base = taken_at_read;
	}
}

/*
 * Ends the write of the pair.
 */
void
vm_phys_book_write_end(
	struct vm_phys_book *book)
{
	/* An even number again: the pair is whole. */
	book->sequence = vm_logic_add(book->sequence, 1U);
}

/*
 * Starts a read of the pair.
 */
uint64_t
vm_phys_book_read_begin(
	const struct vm_phys_book *book)
{
	/* Succeeded: the sequence at the start. */
	return book->sequence;
}

/*
 * Tells whether a read that began at the given sequence saw a whole pair.
 *
 * The pair is whole when no write was open at the start (even number) and
 * none has begun since (the number is the same).
 */
unsigned
vm_phys_book_read_valid(
	const struct vm_phys_book *book,
	uint64_t sequence_before)
{
	/* A write was open when the read began. */
	if ((sequence_before & 1U) != 0)
		return 0;

	/* A write began or ended since. */
	if (book->sequence != sequence_before)
		return 0;

	/* Succeeded: the pair is whole. */
	return 1;
}

/*
 * Tells whether a request that was refused can try again now.
 *
 * A request below a floor waits for memory to be returned: the count of
 * pages freed has to have moved, and the exact free pages must reach the
 * floor and the pages asked.  A review by the clock does not ask that the
 * count moved, because the HAL frees pages without counting them.  A line
 * that needs contiguous pages needs that many pages to have been freed.  A
 * request that the books refused waits for the books to release something.
 * A write that found no memory and no WF token waits for the WF token to be
 * returned; a review by the clock needs only that the token is free now.  A
 * wait without a cause ends at a review by the clock only.
 */
unsigned
vm_shortage_ready(
	const struct vm_shortage *why,
	uint64_t freed_now,
	uint64_t ledger_now,
	uint64_t wf_returns_now,
	uint64_t exact_free,
	uint64_t lf,
	uint64_t lk,
	unsigned wf_free,
	unsigned timed_review)
{
	uint64_t progress;
	uint64_t floor;

	/* The pages freed since the refusal. */
	progress = vm_logic_sub(freed_now, why->freed_mark);

	/* A wait that has no cause to name is over at a review by the clock and at no other time. */
	if (why->cause == VM_SHORTAGE_TIMED) {
		if (timed_review != 0)
			return 1;
		return 0;
	}

	/* A request the books refused waits for a release of the books. */
	if (why->cause == VM_SHORTAGE_LEDGER) {
		if (ledger_now > why->ledger_mark)
			return 1;
		return 0;
	}

	/* A write that went through the file waits for the spare token. */
	if (why->cause == VM_SHORTAGE_IO_FALLBACK) {
		if (wf_returns_now > why->wf_mark)
			return 1;
		if (timed_review != 0 && wf_free != 0)
			return 1;
		return 0;
	}

	/* A line of contiguous pages waits until that many pages were freed. */
	if (why->cause == VM_SHORTAGE_LINE_CONTIG) {
		if (progress < why->pages)
			return 0;
		floor = lf;
	} else {
		/* A floor waits for a page to be freed, but a review by the clock reads the exact free count only. */
		if (timed_review == 0 && progress == 0)
			return 0;
		floor = (why->cause == VM_SHORTAGE_FLOOR_KERNEL) ? lk : lf;
	}

	/* The exact free pages must leave the floor after the request. */
	if (exact_free < vm_logic_add(floor, why->pages))
		return 0;

	/* Succeeded: the request may try again. */
	return 1;
}

/*
 * Gives how long to sleep before a review of memory by the clock.
 *
 * 10 ms, then twice as long each time, up to 1 s.
 */
uint64_t
vm_shortage_review_ms(
	unsigned review)
{
	uint64_t wait;
	unsigned step;

	/* Doubles from the first wait up to the most. */
	wait = VM_SHORTAGE_WAIT_FIRST_MS;
	for (step = 0;
	     step < review && wait < VM_SHORTAGE_WAIT_MAX_MS;
	     step++)
		wait *= 2U;

	/* Succeeded: the wait, at most the cap. */
	return vm_logic_min(wait, VM_SHORTAGE_WAIT_MAX_MS);
}

/*
 * Tells whether a failure of a write may pass.
 *
 * These errors say that memory, a buffer or the device was busy for the
 * moment, or that the writer was interrupted; the data is still dirty and
 * is written again, so the error is not recorded against the file or the
 * mount.
 */
unsigned
vm_writeback_error_transient(
	int error)
{
	/* Names the errors that pass. */
	if (error == EAGAIN || error == ENOMEM || error == ENOBUFS || error == EBUSY || error == EINTR)
		return 1;

	/* Succeeded: any other error is lasting. */
	return 0;
}

/* Sets a token to the free state with nothing alive; keeps its shape. */
static void
vm_io_token_reset(
	struct vm_io_token_state *token)
{
	token->state = VM_IO_TOKEN_STATE_FREE;
	token->nest = 0;
	token->refs = 0;
	token->borrowers = 0;
	token->live = 0;
	token->large_used = 0;
	token->small_used = 0;
	token->budget_used = 0;
}

/* Frees a draining token with no live block and no reference; returns 1 if it did. */
static int
vm_io_token_release_check(
	struct vm_io_token_state *token)
{
	/* Something still uses the token. */
	if (token->live != 0 || token->refs != 0)
		return 0;

	/* Returns the token to the free state. */
	vm_io_token_reset(token);

	/* Succeeded: freed. */
	return 1;
}

/* Takes the lowest clear bit of a bitmap of count bits; gives its index, or UINT64_MAX if none is clear. */
static uint64_t
vm_io_bitmap_take(
	uint64_t *bitmap,
	uint64_t count)
{
	uint64_t index;

	/* Looks for the lowest slot that is free. */
	for (index = 0;
	     index < count;
	     index++) {
		if ((*bitmap & (1ULL << index)) == 0) {
			*bitmap |= 1ULL << index;
			return index;
		}
	}

	/* Succeeded: no slot is free. */
	return UINT64_MAX;
}
