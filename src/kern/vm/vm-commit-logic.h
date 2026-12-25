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
 * log in and kill when ordinary users have used everything else.  A user's
 * anonymous memory and large pinned requests stay kernel_share further
 * short of t_limit, which leaves room for the kernel's small allocations
 * made on a user's behalf.  wmin is the memory kept for anonymous pages and
 * the cache.
 */
struct vm_commit_limits {
	uint64_t t_limit;
	uint64_t p_limit;
	uint64_t wmin;
	uint64_t root_t;
	uint64_t root_p;
	uint64_t kernel_share;
};

/*
 * The most pages a pin may have and still draw on the kernel's share of T:
 * the 16 pages of a request of 64 KiB, the size of the largest command a
 * GPU driver copies in, and the page that the allocator's header adds.
 */
#define VM_COMMIT_SMALL_PIN_PAGES	17U

/* The answer of a limit check. */
enum vm_commit_check {
	VM_COMMIT_CHECK_OK,
	VM_COMMIT_CHECK_OVER_T,
	VM_COMMIT_CHECK_OVER_P
};

/* How a kern_malloc of the page path is charged. */
enum vm_kmalloc_charge_kind {
	VM_KMALLOC_CHARGE_ARENA,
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

/* Prices a kern_malloc of the page path: a block taken from an arena is not charged, any other is charged to the kernel for every page it spans. */
struct vm_kmalloc_charge vm_kmalloc_charge_pages(uint64_t size, uint64_t header, unsigned from_arena);

/* Gives Wmin: the larger of a sixteenth of the RAM and 32 MiB, at most half of what is left after the reserve. */
uint64_t vm_commit_wmin(uint64_t ram_pages, uint64_t r0_pages, uint64_t rres_pages);

/* Gives T and P, Wmin, the reserve for the superuser and the kernel's share, from the sizes of the machine and the reserve. */
struct vm_commit_limits vm_commit_limits_from_reserve(uint64_t r0_pages, uint64_t rres_pages, uint64_t swap_pages, uint64_t ram_pages);

/* Gives the part of the kernel's share that a pin of this many pages must leave free: none for a small one. */
uint64_t vm_commit_pin_share(const struct vm_commit_limits *limits, uint64_t pages);

/* Decides whether adding anon and pinned pages stays inside the limits for this kind of requester; share is what a request that only pins must leave of T for the kernel's small allocations. */
enum vm_commit_check vm_commit_limit_check(enum vm_commit_actor_class actor, const struct vm_commit_limits *limits, uint64_t anon, uint64_t pinned, uint64_t add_anon, uint64_t add_pinned, uint64_t share, unsigned *user_refused);

/* Tells whether the books fit a new T limit, as a swap shrink must ask. */
unsigned vm_commit_total_fits(uint64_t anon, uint64_t pinned, uint64_t t_limit);

/*
 * The floors and the reserve.
 *
 * An I/O token (see below) is one unit of I/O that carries what it needs to
 * finish: an arena of memory set aside at boot, and a budget of pages that
 * it may take from below the floor.  The floors follow from how many tokens
 * there are, how large each kind is and how many CPUs the HAL may be using.
 */

/* The kinds of token: faults and reads (F), writes (W), the page-out worker's own write (W_PAGEOUT), the journal (WJ) and the spare for a write that goes through the file (WF). */
enum vm_io_token_kind {
	VM_IO_TOKEN_F,
	VM_IO_TOKEN_W,
	VM_IO_TOKEN_W_PAGEOUT,
	VM_IO_TOKEN_WJ,
	VM_IO_TOKEN_WF
};

/* The most a block of the arena may span, in pages: the largest block size of a file system (64 KiB) and a header page. */
#define VM_IO_SMAX_PAGES	17U

/* The budget below the floor: three levels of indirect blocks of 16 lines and a slab of line headers each; a write adds one tmpfs frame. */
#define VM_IO_BUDGET_LINES_PAGES	51U
#define VM_IO_BUDGET_TMPFS_PAGES	1U

/* The most a token may hold below the floor: the largest of the budgets, that of a write. */
#define VM_IO_BUDGET_MAX_PAGES	(VM_IO_BUDGET_LINES_PAGES + VM_IO_BUDGET_TMPFS_PAGES)

/* The pages of the HAL's own allocations that a CPU may have outstanding. */
#define VM_FLOOR_HAL_PAGES_PER_CPU	8U

/* The least gap between the two floors, in pages (1 MiB). */
#define VM_FLOOR_GAP_MIN_PAGES		256U

/* The reserve that the old free_min kept: a 512th of the RAM, at least this many pages. */
#define VM_FREE_MIN_OLD_SHARE		512U
#define VM_FREE_MIN_OLD_FLOOR_PAGES	256U

/*
 * The size of one token's memory.
 *
 * The arena is large_slots blocks of up to VM_IO_SMAX_PAGES pages followed
 * by small_pages single pages.  budget is the pages the token may take from
 * below the floor.
 */
struct vm_io_token_shape {
	uint64_t large_slots;
	uint64_t small_pages;
	uint64_t budget;
};

/* How many tokens of each kind there are; the W count includes the page-out worker's and the shared ones, and the journal has one more.  There is one WF in the system and it is not counted in w. */
struct vm_io_token_counts {
	uint64_t f;
	uint64_t w;
	uint64_t wf;
};

/* What the floors are computed from. */
struct vm_floor_input {
	uint64_t token_f;
	uint64_t token_w;
	uint64_t token_wf;
	uint64_t cpus;
	uint64_t free_min_old;
	uint64_t smax_pages;
	struct vm_io_token_shape shape_f;
	struct vm_io_token_shape shape_w;
	struct vm_io_token_shape shape_wj;
	struct vm_io_token_shape shape_wf;
};

/* The floors, in pages. */
struct vm_floors {
	uint64_t arena_pages;
	uint64_t rline;
	uint64_t rhal0;
	uint64_t lk;
	uint64_t delta_k;
	uint64_t lf;
	uint64_t rres;
};

/*
 * The books of the pinned memory, by kind.
 *
 * Each kind is a count of pages; the pinned total of the limits is their
 * sum.
 */
enum vm_pinned_kind {
	VM_PINNED_KERNEL,
	VM_PINNED_PAGES,
	VM_PINNED_EXEC,
	VM_PINNED_META,
	VM_PINNED_PT,
	VM_PINNED_SPACE,
	VM_PINNED_THREAD,
	VM_PINNED_HALFIX,
	VM_PINNED_PIN,
	VM_PINNED_LOCK,
	VM_PINNED_KIND_COUNT
};

struct vm_pinned_book {
	uint64_t kind[VM_PINNED_KIND_COUNT];
};

/*
 * The state of one I/O token.
 *
 * A token is free, in use by a holder (nest counts nested gets of the same
 * thread) or draining: its holder has put it back while allocations or
 * references to it are still alive, so it returns to the free state with
 * the last of them.  large_used and small_used are bitmaps of the arena
 * slots in use; live counts the blocks allocated from them; refs counts
 * the queued requests that keep the token; borrowers counts the other
 * threads that have taken it over for a request.
 */
enum vm_io_token_state_kind {
	VM_IO_TOKEN_STATE_FREE,
	VM_IO_TOKEN_STATE_IN_USE,
	VM_IO_TOKEN_STATE_DRAINING
};

struct vm_io_token_state {
	enum vm_io_token_state_kind state;
	struct vm_io_token_shape shape;
	uint64_t nest;
	uint64_t refs;
	uint64_t borrowers;
	uint64_t live;
	uint64_t large_used;
	uint64_t small_used;
	uint64_t budget_used;
};

/* The results of the token transitions that can free or drain a token. */
#define VM_IO_TOKEN_ERROR	(-1)
#define VM_IO_TOKEN_STILL	0
#define VM_IO_TOKEN_FREED	1
#define VM_IO_TOKEN_DRAINING	2

/* The kinds of block an arena holds, by size. */
enum vm_io_arena_class {
	VM_IO_ARENA_SMALL,
	VM_IO_ARENA_LARGE,
	VM_IO_ARENA_TOO_BIG
};

/* Why an allocation from an arena fell back to the kernel book. */
enum vm_io_alloc_result {
	VM_IO_ALLOC_OK,
	VM_IO_ALLOC_NO_SLOT,
	VM_IO_ALLOC_TOO_BIG,
	VM_IO_ALLOC_NOT_HELD
};

/*
 * The book of the physical floor.
 *
 * snapshot and base are the last exact reading of the free pages and the
 * count of pages taken at the moment it was read; taken counts pages that
 * allocations have settled since boot and only grows; inflight counts the
 * pages allocations have claimed but not yet settled.  The pair (snapshot,
 * base) is rewritten under an odd sequence number, so a reader that sees
 * the number change or an odd one discards what it read.
 */
struct vm_phys_book {
	uint64_t snapshot;
	uint64_t base;
	uint64_t taken;
	uint64_t inflight;
	uint64_t sequence;
};

/* Why a thread waits for memory. */
enum vm_shortage_cause {
	VM_SHORTAGE_FLOOR_FRAME,
	VM_SHORTAGE_FLOOR_KERNEL,
	VM_SHORTAGE_LINE_CONTIG,
	VM_SHORTAGE_LEDGER,
	VM_SHORTAGE_IO_FALLBACK,
	VM_SHORTAGE_TIMED
};

/* A refused request's cause and size, and the counters at the moment it was refused: the pages freed, the releases of the books and the returns of the WF token. */
struct vm_shortage {
	enum vm_shortage_cause cause;
	uint64_t pages;
	uint64_t freed_mark;
	uint64_t ledger_mark;
	uint64_t wf_mark;
};

/* The wait between two looks at memory starts at 10 ms, doubles and stops at 1 s. */
#define VM_SHORTAGE_WAIT_FIRST_MS	10U
#define VM_SHORTAGE_WAIT_MAX_MS		1000U

/* Gives the reserve that the old free_min kept: a 512th of the RAM and no less than 256 pages. */
uint64_t vm_free_min_old(uint64_t ram_pages);

/* Gives the size of the memory of a kind of token. */
struct vm_io_token_shape vm_io_token_shape_for(enum vm_io_token_kind kind);

/* Gives how many tokens of each kind a machine has. */
struct vm_io_token_counts vm_io_token_counts_for(uint64_t cpus, unsigned small_memory);

/* Gives the pages of the arena of one token. */
uint64_t vm_io_arena_pages(const struct vm_io_token_shape *shape, uint64_t smax_pages);

/* Gives the arena, the budget below the floor, the two floors and the reserve. */
struct vm_floors vm_commit_limits_compute(const struct vm_floor_input *input);

/* Fills the floor input for a machine from its CPUs, its RAM and whether it is a small-memory build. */
struct vm_floor_input vm_floor_input_for(uint64_t cpus, uint64_t ram_pages, unsigned small_memory);

/* Gives the pages a fork must have taken before it maps a run: two per page and level, but no more than two per table of the run. */
uint64_t vm_fork_prealloc_pages(uint64_t run_start, uint64_t run_end, const struct vm_pt_shape *shape);

/* Adds pages to a kind of the pinned book; a count that does not fit stops at the maximum. */
void vm_pinned_add(struct vm_pinned_book *book, enum vm_pinned_kind kind, uint64_t pages);

/* Takes pages from a kind; returns 0, or -1 (and changes nothing) when the kind holds fewer pages or does not exist. */
int vm_pinned_sub(struct vm_pinned_book *book, enum vm_pinned_kind kind, uint64_t pages);

/* Gives the sum of the kinds. */
uint64_t vm_pinned_total(const struct vm_pinned_book *book);

/* Adds pages to a kind if the limits allow; the answer is the limit check's. */
enum vm_commit_check vm_pinned_try_add(struct vm_pinned_book *book, enum vm_pinned_kind kind, uint64_t pages, enum vm_commit_actor_class actor, const struct vm_commit_limits *limits, uint64_t anon, unsigned *user_refused);

/* Sorts a block by the size of the arena slot it needs: one page, up to smax pages, or too big. */
enum vm_io_arena_class vm_io_arena_class_for(uint64_t size, uint64_t header, uint64_t smax_pages);

/* Gives the page where a slot of the arena starts, counting from the start of the arena. */
uint64_t vm_io_arena_slot_page(const struct vm_io_token_shape *shape, uint64_t smax_pages, uint64_t slot);

/* Starts a token in the free state with the given memory. */
void vm_io_token_init(struct vm_io_token_state *token, const struct vm_io_token_shape *shape);

/* Tells whether a kind of token is only ever taken without waiting: the holder of one that is busy goes on by another way. */
unsigned vm_io_token_kind_try_only(enum vm_io_token_kind kind);

/* Hands a free token to a holder, without waiting; returns 0, or -1 if it is not free. */
int vm_io_token_take(struct vm_io_token_state *token);

/* Counts a nested get by the holder; returns 0, or -1 if the token is not in use. */
int vm_io_token_nest(struct vm_io_token_state *token);

/* Undoes one get; the last one frees the token or leaves it draining. */
int vm_io_token_put(struct vm_io_token_state *token);

/* Takes a reference for a queued request, or returns -1 if the token is free. */
int vm_io_token_ref(struct vm_io_token_state *token);

/* Drops a reference; the last one of a draining token frees it. */
int vm_io_token_unref(struct vm_io_token_state *token);

/* Lets another thread work for a request that holds a reference; returns 0, or -1 when there is no reference. */
int vm_io_token_adopt(struct vm_io_token_state *token);

/* Ends an adoption, or returns -1 when none is open. */
int vm_io_token_unadopt(struct vm_io_token_state *token);

/* Takes a slot of the arena for a block of the class; gives its number in *slot.  A one-page block that finds no small page takes a free large slot, which it gives back as a large slot. */
enum vm_io_alloc_result vm_io_token_alloc(struct vm_io_token_state *token, enum vm_io_arena_class block, uint64_t *slot);

/* Gives a slot back; a draining token whose last claim ends is freed. */
int vm_io_token_free_slot(struct vm_io_token_state *token, uint64_t slot);

/* Takes pages of the budget below the floor; returns 0, or ENOSPC if the budget would be exceeded. */
int vm_io_token_charge(struct vm_io_token_state *token, uint64_t pages);

/* Gives pages of the budget back; returns 0, or EINVAL if more is given back than was taken. */
int vm_io_token_uncharge(struct vm_io_token_state *token, uint64_t pages);

/* Tells whether pages may be taken below the floor on top of the lines already there and the frames of tmpfs owed (floor_debt). */
unsigned vm_line_below_allowed(uint64_t lines_below, uint64_t floor_debt, uint64_t pages, uint64_t rline);

/* Tells whether a frame of tmpfs may be taken below the floor: the same bound as for a page of the cache, and the frames owed must also leave the budget of one token (VM_IO_BUDGET_MAX_PAGES) of Rline free. */
unsigned vm_tmpfs_below_allowed(uint64_t lines_below, uint64_t floor_debt, uint64_t rline);

/* Tells whether the lines below the floor are past half of what is allowed, so the page-out should be woken. */
unsigned vm_line_below_pressure(uint64_t lines_below, uint64_t rline);

/* Starts a book with the first exact reading. */
void vm_phys_book_init(struct vm_phys_book *book, uint64_t free_pages);

/* Claims pages for an allocation that is about to run. */
void vm_phys_book_claim(struct vm_phys_book *book, uint64_t pages);

/* Gives the free pages the book believes there are, counting every claim. */
uint64_t vm_phys_book_estimate(const struct vm_phys_book *book);

/* Tells whether the estimate leaves at least the floor. */
unsigned vm_phys_book_enough(const struct vm_phys_book *book, uint64_t floor);

/* Ends a claim that was taken: the pages are now allocated. */
void vm_phys_book_settle(struct vm_phys_book *book, uint64_t pages);

/* Ends a claim that was not used. */
void vm_phys_book_cancel(struct vm_phys_book *book, uint64_t pages);

/* Gives the count of taken pages to remember before an exact reading is made. */
uint64_t vm_phys_book_refresh_start(const struct vm_phys_book *book);

/* Opens a write of the pair; the sequence is odd until the write ends. */
void vm_phys_book_write_begin(struct vm_phys_book *book);

/* Stores an exact reading made after refresh_start gave taken_at_read, unless a newer one is already there. */
void vm_phys_book_write_set(struct vm_phys_book *book, uint64_t taken_at_read, uint64_t exact_free);

/* Ends the write of the pair. */
void vm_phys_book_write_end(struct vm_phys_book *book);

/* Starts a read of the pair: returns the sequence to give to read_valid. */
uint64_t vm_phys_book_read_begin(const struct vm_phys_book *book);

/* Tells whether a read that began at the given sequence saw a whole pair. */
unsigned vm_phys_book_read_valid(const struct vm_phys_book *book, uint64_t sequence_before);

/* Tells whether a request that was refused can try again now; wf_returns_now counts the returns of the WF token and wf_free tells whether it is free at this moment. */
unsigned vm_shortage_ready(const struct vm_shortage *why, uint64_t freed_now, uint64_t ledger_now, uint64_t wf_returns_now, uint64_t exact_free, uint64_t lf, uint64_t lk, unsigned wf_free, unsigned timed_review);

/* Gives how long to sleep before the n-th review of memory by the clock, in milliseconds. */
uint64_t vm_shortage_review_ms(unsigned review);

/* Tells whether a failure of a write is one that may pass and so must not be recorded against the file. */
unsigned vm_writeback_error_transient(int error);

#endif
