/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure arithmetic of the commit books.
 *
 * Nothing here takes a lock, allocates, logs or reads kernel state: every
 * function maps its arguments to a number, so that a host test can check
 * the rules at their edges.  The kernel side (the books themselves, the
 * page-table accounting of an address space, the pin paths) calls these
 * functions and owns the locks.
 *
 * All counts are uint64_t, so the arithmetic is the same on a 32-bit and a
 * 64-bit build.  A sum or a product that would not fit stops at UINT64_MAX
 * and a difference stops at 0; a request that large is refused by a limit
 * check instead of wrapping into a small one.
 */

#ifndef KERN_VM_VM_COMMIT_LOGIC_H
#define KERN_VM_VM_COMMIT_LOGIC_H

#include <stddef.h>
#include <stdint.h>

#include <kern/vm-commit.h>

/*
 * Page tables.
 *
 * An address space owns one root table and, below it, tables of several
 * levels.  Level l (1 is the lowest) has one table for each aligned block
 * of PAGE_SIZE * 512^l bytes that holds a mapping.  The root is not counted
 * here.
 */

/* The most levels of tables below a root that any architecture has. */
#define VM_PT_LEVELS_MAX	3U

/* The architectures whose table depth the books know. */
enum vm_pt_arch {
	VM_PT_ARCH_X86_64,
	VM_PT_ARCH_ARM64,
	VM_PT_ARCH_RISCV64,
	VM_PT_ARCH_OTHER
};

/*
 * The geometry of the tables below a root.
 *
 * shift[l - 1] is the base-2 logarithm of the block size of level l.  The
 * shape of an architecture comes from vm_pt_shape_for_arch(); a test may
 * build a smaller shape to count by brute force.
 */
struct vm_pt_shape {
	unsigned levels;
	unsigned shift[VM_PT_LEVELS_MAX];
};

/*
 * One neighbour of a region among the regions that hold mappings.
 *
 * present is 0 when there is no such neighbour.  address is the last byte
 * of the previous region or the first byte of the next region.
 */
struct vm_pt_edge {
	unsigned present;
	uint64_t address;
};

/*
 * How the stack window of the HAL grows its leaf tables.
 *
 * A leaf table serves slots_per_table task stacks.  A destroyed task's
 * stack stays mapped in a cache, so extra_slots more slots than the largest
 * number of live tasks can be mapped at once.
 */
struct vm_pt_window {
	uint64_t slots_per_table;
	uint64_t extra_slots;
};

/* The window of the x86_64 HAL: 2 MiB of 64 KiB slots; 16 cached and 16 retiring stacks. */
#define VM_PT_WINDOW_X86_64_SLOTS_PER_TABLE	32U
#define VM_PT_WINDOW_X86_64_EXTRA_SLOTS		32U

/* Pages of memory one table costs: the table itself and, in the worst case, the HAL's record of it. */
#define VM_PT_PAGES_PER_TABLE	2U

/*
 * Metadata pools.
 *
 * A record of a region lives in a pool of class R, whose slabs the books
 * reserve, or in a pool of class F, which the books do not count because
 * every record of it can be reclaimed.
 */
enum vm_meta_class {
	VM_META_CLASS_R,
	VM_META_CLASS_F
};

/* Records that one slab page holds, for the two pools whose size is fixed. */
#define VM_META_PAGE_PER_SLAB		32U
#define VM_META_PRIVATE_PER_SLAB	24U

/* What backs the pages of a region. */
enum vm_logic_backing {
	VM_LOGIC_BACKING_ANON,
	VM_LOGIC_BACKING_FILE,
	VM_LOGIC_BACKING_DEVICE
};

/*
 * What the books need to know about a region to price its metadata.
 *
 * size and commit_size are bytes.  commit_size is 0 for a region whose
 * pages are not charged to the commit (PROT_NONE, read-only private
 * mappings).  snapshot is set for a region that maps an exec snapshot.
 */
struct vm_region_charge_input {
	enum vm_logic_backing backing;
	unsigned shared;
	unsigned snapshot;
	uint64_t size;
	uint64_t commit_size;
};

/*
 * The metadata one region reserves: the pool class of its records and the
 * number of mapping records (page_slots) and private-page records
 * (private_slots) it may have alive at once.  Both are 0 in class F.
 */
struct vm_region_slots {
	enum vm_meta_class meta_class;
	uint64_t page_slots;
	uint64_t private_slots;
};

/* What a pinned page is, for the price of pinning it. */
enum vm_pin_page_kind {
	VM_PIN_PAGE_PRIVATE,
	VM_PIN_PAGE_OBJECT,
	VM_PIN_PAGE_DEVICE
};

/*
 * The price of pinning one page: pages for the pinned book and private-page
 * records to reserve in the metadata pool.
 */
struct vm_pin_amount {
	uint64_t pin_pages;
	uint64_t private_slots;
};

/* Who asks for a reservation. */
enum vm_commit_actor_class {
	VM_COMMIT_ACTOR_USER,
	VM_COMMIT_ACTOR_PRIV
};

/*
 * The limits that follow from the size of the machine.
 *
 * t_limit bounds anon + pinned and p_limit bounds pinned.  A user request
 * stays root_t and root_p short of them, so that the superuser can still
 * log in and kill when ordinary users have used everything else.  wmin is
 * the memory kept for anonymous pages and the cache.
 */
struct vm_commit_limits {
	uint64_t t_limit;
	uint64_t p_limit;
	uint64_t wmin;
	uint64_t root_t;
	uint64_t root_p;
};

/* The answer of a limit check. */
enum vm_commit_check {
	VM_COMMIT_CHECK_OK,
	VM_COMMIT_CHECK_OVER_T,
	VM_COMMIT_CHECK_OVER_P
};

/* How a kern_malloc of the page path is charged. */
enum vm_kmalloc_charge_kind {
	VM_KMALLOC_CHARGE_TOKEN_BUDGET,
	VM_KMALLOC_CHARGE_KERNEL
};

/* The book and the page count a kern_malloc of the page path is charged to. */
struct vm_kmalloc_charge {
	enum vm_kmalloc_charge_kind kind;
	uint64_t pages;
};

/* The memory that is kept for the system, in pages, at the sizes the design names. */
#define VM_COMMIT_MIB_PAGES(mib)	(((uint64_t)(mib) * 1048576ULL) / VM_COMMIT_PAGE_SIZE)

/* Gives the table depth of an architecture; an unknown one gets the deepest, which is the safe side. */
struct vm_pt_shape vm_pt_shape_for_arch(enum vm_pt_arch arch);

/* Counts the tables that [start, end) alone needs below the root. */
uint64_t vm_pt_tables_for_range(uint64_t start, uint64_t end, const struct vm_pt_shape *shape);

/* Counts the tables that adding [start, end) between two neighbours adds to an address space. */
uint64_t vm_pt_add_delta(const struct vm_pt_edge *prev, uint64_t start, uint64_t end, const struct vm_pt_edge *next, const struct vm_pt_shape *shape);

/* Counts the tables that removing [start, end) frees, given the neighbours that remain at that moment. */
uint64_t vm_pt_remove_delta(const struct vm_pt_edge *prev, uint64_t start, uint64_t end, const struct vm_pt_edge *next, const struct vm_pt_shape *shape);

/* Prices a number of tables in pages of the pinned book. */
uint64_t vm_pt_pages_for_tables(uint64_t tables);

/* Tells whether a region holds mappings in the page tables: any region with a protection, and a device region always. */
unsigned vm_pt_region_is_target(enum vm_logic_backing backing, unsigned prot_none);

/* Gives how many leaf tables the stack window needs for the most tasks alive at once. */
uint64_t vm_pt_window_tables(uint64_t max_tasks, const struct vm_pt_window *window);

/* Gives how many tables the window must add to hold max_tasks when current tables exist. */
uint64_t vm_pt_window_tables_to_add(uint64_t current_tables, uint64_t max_tasks, const struct vm_pt_window *window);

/* Prices the slabs a pool needs: the larger of the slabs its reserved records fill and the slabs that exist. */
uint64_t vm_commit_meta_charge(uint64_t slots, uint64_t slabs, uint64_t per_slab);

/* Tells whether the slabs that exist are more than the reserved records need. */
unsigned vm_commit_meta_overrun(uint64_t slots, uint64_t slabs, uint64_t per_slab);

/* Gives the class and the record slots a region reserves. */
struct vm_region_slots vm_region_charge(const struct vm_region_charge_input *input);

/* Prices the pin of one page: the pinned-book pages and the private-page records. */
struct vm_pin_amount vm_pin_charge(enum vm_pin_page_kind kind, enum vm_meta_class pool);

/* Prices an exec snapshot range, given as an offset and a length in bytes, in pages of the exec book. */
uint64_t vm_exec_charge(uint64_t offset, uint64_t length);

/* Prices a kern_malloc of the page path: the size and the header decide the book and the pages. */
struct vm_kmalloc_charge vm_kmalloc_charge_pages(uint64_t size, uint64_t header, unsigned in_token);

/* Gives Wmin: the larger of a sixteenth of the RAM and 32 MiB, at most half of what is left after the reserve. */
uint64_t vm_commit_wmin(uint64_t ram_pages, uint64_t r0_pages, uint64_t rres_pages);

/* Gives T and P, Wmin and the reserve for the superuser, from the sizes of the machine and the reserve. */
struct vm_commit_limits vm_commit_limits_from_reserve(uint64_t r0_pages, uint64_t rres_pages, uint64_t swap_pages, uint64_t ram_pages);

/* Decides whether adding anon and pinned pages stays inside the limits for this kind of requester. */
enum vm_commit_check vm_commit_limit_check(enum vm_commit_actor_class actor, const struct vm_commit_limits *limits, uint64_t anon, uint64_t pinned, uint64_t add_anon, uint64_t add_pinned, unsigned *user_refused);

/* Tells whether the books fit a new T limit, as a swap shrink must ask. */
unsigned vm_commit_total_fits(uint64_t anon, uint64_t pinned, uint64_t t_limit);

#endif
