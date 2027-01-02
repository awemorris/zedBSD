/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the heap, shared by the files of vm/ and by nobody else.
 */

#ifndef KEILAND_BROWSER_VM_INTERNAL_H
#define KEILAND_BROWSER_VM_INTERNAL_H

#include "vm/vm.h"
#include "vm/bytecode.h"
#include "vm/jit/jit.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <assert.h>

/* The heap's own part of struct vm_heap. */
#if VM_HEAP_NEW
#include "vm/heap-space.h"
#endif

/* How many steps of long native functions go between two looks at the request to end the task (a power of two, less one). */
#define VM_STEPS_MASK		0xFFFU

/* The alignment of a block's first cell and of a large cell, and the size of the smallest cell. */
#define VM_CELL_ALIGN		16U

/* The bytes a cell's size counts by (struct vm_cell): every cell is at a multiple of it (the low three bits of a boxed pointer are free). */
#define VM_CELL_UNIT		8U

/* The one-unit strings below this unit are cached as atoms in the heap. */
#define VM_CHAR_ATOMS		256U

/* The places the slots of an object may begin at, in values: a structure that begins with an object is smaller than this many. */
#define VM_SHAPE_ROOTS		32U

#if !VM_HEAP_NEW
/* The size and alignment of a block of small cells. */
#define VM_BLOCK_SIZE		(64U * 1024U)

/* The most cells a block can hold (all of the smallest size). */
#define VM_BLOCK_CELLS_MAX	(VM_BLOCK_SIZE / VM_CELL_ALIGN)

/* How many size classes of small cells there are. */
#define VM_SIZE_CLASSES		37U

/* The largest small cell; anything larger gets an allocation of its own. */
#define VM_SMALL_MAX		4096U

/*
 * One 64 KiB block of cells of one size.
 *
 * The cells start at first_offset.  A cell is in use when its allocated
 * bit is set; the marked bits are only meaningful during a collection, and
 * so are the pinned bits, which a collection that may move cells sets for
 * the cells it must leave where they are (one reached by a mark by value or
 * a stack word).  A block of the young pool has its pinned bits after this
 * header; an old block has none (NULL) until the first collection that may
 * move old cells.
 * Free cells are chained through their first word in the heap's free list
 * for the block's size class and kind: eager is 1 for the cells of types
 * whose finalize runs at the collection and 0 for the cells that may be
 * finalized later (VM_CELL_LAZY_SWEEP, or no finalize), and a block holds
 * cells of one kind.
 *
 * live counts the cells the last mark reached.  A block of the lazy kind is
 * not swept by the collection that leaves it: its dead cells (dead, still
 * set in allocated and not in marked) are finalized later, when the block is
 * unswept and taken by an allocation or the idle sweep (state, below), or
 * before the next mark.
 *
 * In a block of the young pool used is the index from which the next free
 * cell is looked for, unswept_next chains the blocks with free cells of
 * a size class, and next chains the free blocks, or the ones in use.
 *
 * finalizes tells whether a cell of the block may have a type with a
 * finalizer (always for an old block), and dirty_next chains the old blocks
 * with a dirty card (those whose clean byte is 0).
 *
 * lost tells, during a collection, that a cell of the block was marked while
 * the mark stack had no room for it; lost_next chains those blocks.
 */
#define VM_BLOCK_SWEPT		0U
#define VM_BLOCK_UNSWEPT	1U
#define VM_BLOCK_EMPTY		2U

/*
 * The role of a block (block->role).  A block of the old cells is OLD; the
 * blocks of the young pool (one aligned region per heap) are FREE, YOUNG
 * (they hold young cells, each with its age, and take new ones where they
 * have room) or TO (a block that holds survivors of the running minor
 * collection: the ones it copied there, and the ones that stayed where they
 * were because they are pinned or no copy found room; the collection's end
 * makes it YOUNG again).
 */
#define VM_ROLE_OLD		0U
#define VM_ROLE_FREE		1U
#define VM_ROLE_YOUNG		2U
#define VM_ROLE_TO		3U

/* The oldest age a young cell can have (the minor collections it lived through). */
#define VM_AGE_MAX		15U

struct vm_block {
	/* The cards of the write barrier (VM_HEAP_CARD_*: dirty 0, clean 0xFF), and 1 when every card is clean. */
	uint8_t cards[VM_HEAP_CARDS];
	uint8_t clean;
	uint8_t lost;
	struct vm_block *next;
	uint32_t cell_size;
	uint32_t cell_count;
	uint32_t first_offset;
	uint32_t used;
	uint32_t size_class;
	uint32_t eager;
	uint32_t live;
	uint32_t dead;
	uint32_t state;
	uint32_t cell_recip;
	uint32_t role;
	uint32_t finalizes;
	uint8_t *ages;
	uint8_t *pinned;
	struct vm_block *unswept_next;
	struct vm_block *dirty_next;
	struct vm_block *lost_next;
	uint8_t allocated[VM_BLOCK_CELLS_MAX / 8U];
	uint8_t marked[VM_BLOCK_CELLS_MAX / 8U];
};

/*
 * A cell a collection moved, until the collection ends: its type (which is
 * written and read as that of a struct vm_cell) is vm_forwarded_type, and in
 * place of the rest of its header is the cell's new address.
 */
struct vm_forwarded {
	const struct vm_cell_type *type;
	struct vm_cell *to;
};

extern const struct vm_cell_type vm_forwarded_type;

/* The barrier (vm_heap_barrier_card) finds the cards and the clean byte at the block's start without the structure. */
_Static_assert(offsetof(struct vm_block, cards) == 0, "the cards begin the block");
_Static_assert(offsetof(struct vm_block, clean) == VM_HEAP_CARDS_CLEAN, "the clean byte follows the cards");
_Static_assert(sizeof(struct vm_forwarded) <= sizeof(struct vm_cell), "a cell without fields has room for its new address");
_Static_assert(VM_BLOCK_SIZE == VM_HEAP_BLOCK_MASK + 1U, "the barrier's block mask is the block size");
_Static_assert((VM_BLOCK_SIZE >> VM_HEAP_CARD_SHIFT) == VM_HEAP_CARDS, "the cards cover the block");

#endif

/* A lazy value is no cell, no number and no constant (vm_value_is_lazy). */
_Static_assert((VM_VALUE_LAZY_TAG & VM_VALUE_OTHER_TAG) != 0U, "a lazy value has the constants' bit, so it is no cell");
_Static_assert((((VM_VALUE_LAZY_MAX + 0ULL) << VM_VALUE_LAZY_SHIFT) | VM_VALUE_LAZY_TAG) < VM_VALUE_DOUBLE_OFFSET,
    "the greatest lazy value is below the numbers");
_Static_assert(((((VM_VALUE_LAZY_MAX + 0ULL) << VM_VALUE_LAZY_SHIFT) | VM_VALUE_LAZY_TAG) & VM_VALUE_INT32_TAG) == 0U,
    "no lazy value has a number's tag");
_Static_assert(VM_VALUE_LAZY_TAG != VM_VALUE_EMPTY && VM_VALUE_LAZY_TAG != VM_VALUE_NULL && VM_VALUE_LAZY_TAG != VM_VALUE_FALSE &&
    VM_VALUE_LAZY_TAG != VM_VALUE_TRUE && VM_VALUE_LAZY_TAG != VM_VALUE_UNDEFINED, "the lazy tag is no small constant");
_Static_assert((VM_VALUE_EMPTY & 0xFFU) != VM_VALUE_LAZY_TAG && (VM_VALUE_NULL & 0xFFU) != VM_VALUE_LAZY_TAG &&
    (VM_VALUE_FALSE & 0xFFU) != VM_VALUE_LAZY_TAG && (VM_VALUE_TRUE & 0xFFU) != VM_VALUE_LAZY_TAG &&
    (VM_VALUE_UNDEFINED & 0xFFU) != VM_VALUE_LAZY_TAG, "no small constant reads as a lazy value");

#if !VM_HEAP_NEW
/*
 * The reciprocal of a cell size, for the index of a cell: 0xFFFFFFFF divided
 * by the size, plus one, which is 2^32 divided by the size rounded up.
 */
#define VM_CELL_RECIP(cell_size)	(0xFFFFFFFFU / (uint32_t)(cell_size) + 1U)

/*
 * Tells the index of the cell that a byte distance from the block's first
 * cell falls in: the distance divided by the cell size, by a multiplication
 * (the distance is below the block's size, so the product is exact).
 */
static __inline uint32_t
vm_block_cell_index(
	const struct vm_block *block,
	uint32_t distance)
{
	/* Multiplies by the reciprocal and drops the fraction. */
	return (uint32_t)(((uint64_t)distance * block->cell_recip) >> 32);
}

/*
 * Gives the cells of a block whose first byte lies in a card: their indexes
 * run from *first up to (not including) *end, an empty range when no cell
 * starts there.  A store into a cell dirties the card of the cell's start,
 * so these are the cells a dirty card stands for.  The ends are the ceilings
 * of the card's bounds over the cell size, which the reciprocal gives (the
 * distances stay far below the range where it is exact).
 */
static __inline void
vm_block_card_cells(
	const struct vm_block *block,
	uint32_t card,
	uint32_t *first,
	uint32_t *end)
{
	uint32_t start;
	uint32_t stop;

	/* The card's bytes, which may lie before the first cell. */
	start = card << VM_HEAP_CARD_SHIFT;
	stop = start + (1U << VM_HEAP_CARD_SHIFT);
	*first = 0;
	*end = 0;
	if (stop <= block->first_offset)
		return;

	/* The first cell starting at or after each bound, the last one cut at the block's cells. */
	if (start > block->first_offset)
		*first = vm_block_cell_index(block, start - block->first_offset + block->cell_size - 1U);
	*end = vm_block_cell_index(block, stop - block->first_offset + block->cell_size - 1U);
	if (*end > block->cell_count)
		*end = block->cell_count;
	if (*first > *end)
		*first = *end;
}

/*
 * A cell too large for a block, with its own allocation.
 *
 * The header comes first and the cell follows at an aligned offset; the
 * large cells are kept sorted by address so a stack word can be looked up.
 * The ones with a dirty card are chained by dirty_next, and the ones marked
 * while the mark stack had no room for them by lost_next.
 */
struct vm_large {
	size_t size;
	int marked;
	uint8_t card;
	uint8_t reserved[3];
	struct vm_large *dirty_next;
	struct vm_large *lost_next;
};

#endif

/*
 * A tracer and the context it is called with.
 */
struct vm_tracer_entry {
	vm_tracer tracer;
	void *context;
};

/*
 * A cell with weak references that the running collection reached, and its
 * type's weak part.
 */
struct vm_weak_entry {
	struct vm_cell *cell;
	const struct vm_weak_type *type;
};

#if !VM_HEAP_NEW
/*
 * One ephemeron waiting for its key: the value is marked when the key is.
 *
 * The entries of a heap's index are chained by next through heads, keyed by
 * the key's address; the key is NULL once the entry has fired.
 */
struct vm_ephemeron {
	struct vm_cell *key;
	vm_value value;
	uint32_t next;
};
#endif

/*
 * The atoms of a heap: an open-addressing table of interned strings.
 *
 * slots is a power of two long; an empty slot is NULL.  Atoms are never
 * removed, so no tombstones are needed.
 */
struct vm_atom_table {
	struct vm_string **slots;
	size_t capacity;
	size_t count;
};

/*
 * The first properties of a function and of the prototype it is made with,
 * whose shapes the heap remembers: length, then name, then prototype on the
 * function; constructor on its prototype object.
 */
enum {
	VM_FIRST_LENGTH,
	VM_FIRST_NAME,
	VM_FIRST_PROTOTYPE,
	VM_FIRST_CONSTRUCTOR,
	VM_FIRST_COUNT
};

/* The most pairs of types the check of the barrier names once each when it only reports. */
#define VM_VERIFY_PAIRS		64U

/*
 * A garbage-collected heap.
 */
/* How many compiled sources a heap keeps. */
#define VM_KEPT_CODE_MAX	16U

/*
 * What adding a table of lazy accessors to an object of one shape made
 * (vm_object_add_lazy_accessors): the shape it was added to, the shape with
 * the table's keys, the number of the table's indices and the attributes of
 * its properties (the same every time first is given), and the values of the
 * new slots.  The collector visits the shapes of every layout (vm/shape.c),
 * and lazy values are no cells.
 */
struct vm_lazy_layout {
	struct vm_lazy_layout *next;
	uint32_t first;
	uint32_t indices;
	uint32_t attributes;
	struct vm_shape *from;
	struct vm_shape *to;
	uint32_t count;
	vm_value values[];
};

#if VM_GC_TEST_STACK
/* How many threads may have a heap's tasks at once, each while the one before it waits. */
#define VM_TEST_STACKS		16U

/* The stack of a thread that runs the heap's tasks: where it ends, and the thread, by the address of a variable each has of its own. */
struct vm_test_stack {
	const void *base;
	const void *thread;
};

/* The most replaced objects the test of replacing objects fills between two looks at them. */
#define VM_TEST_STALES		256U

/* What was filled of a replaced object: the cell, its slots and elements, and how many values they are. */
struct vm_test_stale {
	const struct vm_cell *cell;
	const vm_value *words;
	size_t count;
};
#endif

struct vm_heap {
#if VM_HEAP_NEW
	/* What the heap's own files have (vm/heap-space.h), and the start of it, which the inline functions read (vm/cell.h); first. */
	union {
		struct heap_space space;
		struct vm_heap_head head;
	};
#else
	/* The ranges of the write barrier (vm.h); first, so that the barrier's inline code reads them without the structure. */
	struct vm_heap_head head;

	/* The range of the young cells' blocks (empty while the heap has none). */
	uintptr_t young_base;
	uintptr_t young_size;
#endif

	/* The next identity an object is given. */
	uint32_t next_identity;

#if !VM_HEAP_NEW
	/* The blocks of small cells, and each size class's free cells (lazy kind first, then eager). */
	struct vm_block *blocks;
	void *free_lists[2][VM_SIZE_CLASSES];

	/* The blocks of the lazy kind the last collection left unswept, by size class, and how many there are. */
	struct vm_block *unswept[VM_SIZE_CLASSES];
	size_t unswept_blocks;

	/* The set of block addresses (open addressing, NULL is empty) for looking up stack words. */
	struct vm_block **block_set;
	size_t block_set_capacity;
	size_t block_count;

	/* The large cells' headers, sorted by address. */
	struct vm_large **large;
	size_t large_count;
	size_t large_capacity;

	/* The old blocks and the large cells with a dirty card, which a collection of the young cells looks at. */
	struct vm_block *dirty_blocks;
	struct vm_large *dirty_large;

	/* The lowest and highest address of any cell, for rejecting stack words quickly. */
	uintptr_t lowest;
	uintptr_t highest;

	/*
	 * The byte counts that decide when to collect, and the limit on live
	 * bytes: an allocation looks at the collector once threshold bytes were
	 * allocated since the last collection, and a collection is due at
	 * collect_at (the same count, unless work comes before it), which is
	 * never fewer than least_bytes but in the tests of the collector.
	 */
	size_t live_bytes;
	size_t live_cells;
	size_t allocated_since;
	size_t threshold;
	size_t collect_at;
	size_t least_bytes;
	size_t limit;

	/*
	 * The bytes outside the heap that its cells own (vm_heap_external):
	 * they count for when to collect, and not for the limit.  Of those told
	 * of since the last collection external_since still count in
	 * allocated_since.
	 */
	size_t external_bytes;
	size_t external_since;
#endif

	/*
	 * After how many more calls from C the interpreter clears the part of
	 * the C stack that is not in use (HEAP_STALE_CALLS after a collection
	 * and when a cell takes much memory outside the heap, then down to 0).
	 */
	unsigned stack_stale;

	/* The bottom of the C stack the collector scans up to. */
	const void *stack_base;

	/* How many bytes of the C stack from its base may be used without a closer look (vm_stack_step); 0 until the first look, and while pins_short. */
	size_t stack_budget;

	/* The compiled code of the embedder's own sources, kept to run again in other realms of this heap (keyed by the source's address). */
	const void *kept_keys[VM_KEPT_CODE_MAX];
	struct vm_code *kept_codes[VM_KEPT_CODE_MAX];

	/* The layouts of the tables of lazy accessors added to objects (struct vm_lazy_layout). */
	struct vm_lazy_layout *lazy_layouts;

	/* The roots: slots holding a cell, and tracers of subsystems. */
	struct wb_vector roots;
	struct wb_vector tracers;

	/* The cells traced whole by every collection of the young cells, whose writes need no barrier (vm_heap_scan_always). */
	struct wb_vector always;

#if !VM_HEAP_NEW
	/*
	 * The cells marked and not yet traced: the stack's items, how many there
	 * are and how many it has room for; whether the running collection was
	 * refused memory for more, and the blocks and the large cells with a cell
	 * that was marked without room and is still to be traced (heap_drain).
	 */
	struct vm_cell **mark_items;
	size_t mark_count;
	size_t mark_capacity;
	int mark_full;
	struct vm_block *lost_blocks;
	struct vm_large *lost_large;

	/*
	 * The cells with weak references the running collection reached (struct
	 * vm_weak_entry), whether it was refused memory for them, and what a walk
	 * over the marked cells has them do then (HEAP_WEAK_*, vm/heap.c).
	 */
	struct wb_vector weak;
	int weak_lost;
	int weak_walk;

	/*
	 * The index of the ephemerons whose keys are not marked yet, built only
	 * by a collection that needs many rounds: the entries (count used, of
	 * capacity), the chains' heads (bucket_count, a power of two, twice the
	 * capacity), and whether the running collection is indexing.  All of it
	 * is empty between collections.
	 */
	struct vm_ephemeron *ephemerons;
	size_t ephemeron_count;
	size_t ephemeron_capacity;
	uint32_t *ephemeron_heads;
	size_t ephemeron_bucket_count;
	int ephemeron_indexing;

	/* Whether a collection is running (allocation is refused inside one). */
	int collecting;

	/* Whether every allocation collects first (a test's way to meet the collector at each point). */
	int stress;

	/*
	 * The test of moving (vm_heap_set_move_stress): whether every collection
	 * moves each cell it may move, the bytes allocated between two such
	 * collections (0: the usual threshold), the cells the running one moved
	 * (their old places, poisoned and kept out of use until the next
	 * collection), and how many it moved in all.
	 */
	int move_stress;
#if VM_GC_TEST_STACK
	/* The test of replacing objects (vm_heap_grows_always). */
	int grow_always;
#endif
	size_t move_every;
	struct wb_vector moved;
	size_t moved_cells;

	/* The cell or the tracer the collector is tracing now, to name the holder of a reference it must not find. */
	const struct vm_cell *tracing;
	vm_tracer tracing_tracer;

	/* How deep the pretenure scopes are (vm_heap_pretenure_begin): every cell is made old inside one. */
	unsigned pretenure;

	/*
	 * The young cells: the pool's blocks (young_base and young_size are its
	 * range; it is taken at the first young cell), how many it has, the
	 * blocks Eden may fill and those kept for the survivors, how many are
	 * free, the free ones (the last one freed first, which the caches may
	 * still hold) and the ones in use, whether the heap makes no young cells for now (it found no
	 * memory for the pool, or was told to choose) and whether it never
	 * does (as long as the environment does not ask for them), the block of each size class that new cells are put in and the
	 * ones with free cells to take after it, the TO block of each size
	 * class, how many TO blocks the running minor collection took, and the
	 * young bytes.
	 */
	uint32_t pool_count;
	uint32_t eden_budget;
	uint32_t survivor_budget;
	uint32_t free_count;
	struct vm_block *pool_free;
	struct vm_block *pool_used;
	int young_off;
	int young_none;
	struct vm_block *eden_current[VM_SIZE_CLASSES];
	struct vm_block *eden_partial[VM_SIZE_CLASSES];
	struct vm_block *to_current[VM_SIZE_CLASSES];
	uint32_t to_count;
	size_t young_bytes;

	/*
	 * The young bytes the last minor collection left, and the bytes of the
	 * cells made old since because no block of their size class had room:
	 * with the young cells made since, what was allocated since the last
	 * minor collection, which the next one waits for (heap_eden_block).
	 */
	size_t young_kept;
	size_t young_diverted;

	/*
	 * When a heap told to choose makes young cells: the live bytes a major
	 * collection must leave for them to start (0: the heap does not choose,
	 * it always makes them, or never), the minor collections of the running
	 * trial with the young bytes they were given, those they made old and
	 * the time they took, compared with the last major collection's
	 * (last_collect_us).  After a trial that took longer, and in any heap
	 * after a pool it found no memory for: the time from which the next may
	 * start and how long the wait after it will be, should it fail.
	 */
	size_t young_from;
	unsigned trial_minors;
	size_t trial_made;
	size_t trial_promoted;
	int64_t trial_us;
	int64_t young_retry;
	int64_t young_wait;

	/* Whether the running collection marks old cells only, neither moving nor checking (vm_heap_mark_reached's short way). */
	int mark_plain;

	/*
	 * The running minor collection: whether one runs, whether the slots it
	 * just marked or fixed refer to a young cell (a card stays dirty then), whether a
	 * copy found no room among the old cells, the bytes of the live young
	 * cells by age, the age from which they are made old (and the most it
	 * may be), the cells it made old (whose cards it dirties when they
	 * refer to young cells), the bytes it made old, and those of them that
	 * were younger than the oldest age.
	 */
	int minor;
	int young_seen;
	int promotion_failed;
	size_t live_by_age[VM_AGE_MAX + 1U];
	unsigned tenure_threshold;
	unsigned tenure_max;
	struct wb_vector promoted;
	size_t promoted_bytes;
	size_t premature_bytes;
	size_t minor_collections;

	/*
	 * The tests of the young cells: a minor collection every so many young
	 * cells (0: when Eden is full) and the count to it, the copies to the old
	 * cells that fail from the nth on (0: none), the young blocks per
	 * thousand taken as pinned, and the seed that picks them.
	 */
	size_t minor_every;
	size_t minor_countdown;
	size_t fail_promote;
	size_t promote_attempts;
	unsigned pin_permille;
	uint32_t pin_seed;
#endif

	/*
	 * The check of the write barrier (vm_heap_set_verify): its mode
	 * (VM_GC_VERIFY_*), whether the cards are trusted (they are from the
	 * first collection after the check began, or from the start when it
	 * began with the heap), the collection every so many allocations it
	 * asks for (the bytes allocated between two, 0: the usual
	 * threshold), the cell whose slots the check reads with its card,
	 * how many unremembered slots it found, and the pairs of types it
	 * named already when it only reports.
	 */
	int verify;
#if !VM_HEAP_NEW
	int verify_armed;
	size_t verify_every;
	struct vm_cell *verify_owner;
	const uint8_t *verify_card;
	size_t verify_violations;
	const struct vm_cell_type *verify_pairs[VM_VERIFY_PAIRS][2];
	size_t verify_pair_count;

	/*
	 * What each cell referred to at the last collection, for the check of
	 * every reference gained since then (vm_heap_set_verify_edges; NULL
	 * without it), and whether a collection is reading the references now.
	 */
	struct vm_heap_edges *edges;
	int edges_reading;

	/* How deep the heap is lent to another thread (vm_heap_lend): no collection while it is. */
	unsigned lent;
#endif

	/* What lets go of cells the embedder keeps when the limit is reached (vm_heap_set_pressure), and its context. */
	vm_pressure pressure;
	void *pressure_context;

	/* What a native call leaves for its end (vm_heap_set_reactions), how many times it was left, and the natives running. */
	vm_reactions reactions;
	void *reactions_context;
	uint64_t reactions_queued;
	unsigned native_depth;

#if !VM_HEAP_NEW
	/* The counts for vm_heap_stats. */
	size_t collections;
	size_t freed_cells;
#endif

	/* The live bytes the last collection left, as added to the process's counter. */
	size_t stats_live_bytes;

#if !VM_HEAP_NEW
	/* How long the last collection took and the sweeps the allocations made since, and those between the last two without young cells (a sweep of the waiting thread is in neither, for it held up nothing), in microseconds, and 1 while a collection runs because the heap's thread waits (vm_heap_idle_collect). */
	int64_t last_collect_us;
	int64_t sweep_us;
	int64_t last_sweep_us;
	int idle_collect;
#endif

	/* The heap's atoms, and while several threads make them, whether the calling one may now (vm_heap_share_strings; NULL while only one does). */
	struct vm_atom_table atoms;
	int (*strings_held)(void);

	/* The atoms of the keys asked for most often (VM_COMMON_KEY_*), made with the heap and as lasting as its atoms. */
	struct vm_string *common_keys[VM_COMMON_KEY_COUNT];

	/* The atoms of the one-unit strings below VM_CHAR_ATOMS, made when first asked for (the atom table keeps them alive). */
	struct vm_string *char_atoms[VM_CHAR_ATOMS];

	/*
	 * The roots of the shape trees (no properties), by where the slots of
	 * their objects begin (VM_SLOT_BASE, in values), made with the heap and
	 * registered as roots.
	 */
	struct vm_shape *root_shapes[VM_SHAPE_ROOTS];

	/*
	 * The shapes of a new function's first properties (VM_FIRST_*), made
	 * when the first function is given them and taken as they are by every
	 * function after.  They are roots too.
	 */
	struct vm_shape *first_shapes[VM_FIRST_COUNT];

	/* The heap's tasks: its own agent, and the agent its tasks run in (own_agent unless its user shares one). */
	struct vm_agent own_agent;
	struct vm_agent *agent;

	/* The steps of long native functions counted (vm_heap_count_step), the heap's thread's alone. */
	uint32_t steps;

	/* How often a read or a write by an entry met a stale object since the last collection (vm_heap_followed). */
	size_t stale_follows;

	/* The agent's one microtask queue (struct vm_job), the realms with rejections to report, whether a checkpoint is running, and how often the queue was dropped. */
	struct wb_vector jobs;
	struct wb_vector rejecting;
	/* The last number vm_heap_rejection_number gave. */
	uint32_t rejection_numbers;
	int jobs_running;
	uint64_t jobs_generation;

	/*
	 * The values the running job keeps (vm_kept_add), roots until it ends, and the number of the job, from 1: a
	 * holder whose note says the same number has its value among them.
	 */
	struct wb_vector kept;
	uint64_t kept_epoch;

	/* The states of the FinalizationRegistry objects: those that wait for their calls, first and last (roots), and all the others. */
	struct vm_finalization *finalizing;
	struct vm_finalization *finalizing_last;
	struct vm_finalization *finalizations;

	/*
	 * The state of the task whose script runs (VM_VALUE_UNDEFINED for none): a value the embedder puts and reads
	 * (the scheduler's signal and priority).  A microtask takes the one of when it was asked for, and has it while it runs.
	 */
	vm_value task_state;

	/*
	 * The embedder's table of the agent's private names (VM_VALUE_UNDEFINED until it puts one): an object from a
	 * name to the symbol that keys it in an object, the same for every realm of the heap.  A root of the heap's.
	 */
	vm_value private_names;

	/* How many runs of script (any realm's) are on the heap's thread's stack: HTML's JavaScript execution context stack is empty at 0. */
	unsigned script_depth;

	/*
	 * The innermost run of the interpreter of any realm of the heap (NULL when none), and while a callback runs that
	 * a script queued, the realm of that script (HTML's backup incumbent) with the run that was innermost when the
	 * callback began: the runs from there out are not looked at for the incumbent (vm_incumbent_realm).
	 */
	struct interpreter *running;
	struct vm_realm *incumbent;
	struct interpreter *incumbent_floor;

	/*
	 * How the global variable caches fared since they were last added to the process's counters: hits answered by the
	 * instructions' own functions (machine code's short functions count none), misses looked at, misses given up on.
	 */
	uint64_t ic_global_counts[3];

	/* The just-in-time compilers' part: their configuration and mode, the units' states, the code memory and the counts. */
	struct vm_jit_heap jit;

#if !VM_HEAP_NEW
	/*
	 * What else the test of moving does (heap_parse_move): the collections
	 * the places of the dead cells are kept poisoned for (0: the dead cells
	 * are not poisoned), and the kinds of cells the words of the C stack do
	 * not keep (HEAP_BLIND_*, 0: the stack keeps all, as it always does in a
	 * program not built with VM_GC_TEST_STACK).
	 */
	size_t move_dead;
	unsigned move_blind;

	/*
	 * What C code told the collector of (vm/gc.h, vm/heap-pin.c), beside
	 * the pins of the running functions, which are in the head: the
	 * highest their stack was at a collection; how many stretches that
	 * must not collect the running code is in; the slots that live long;
	 * and the functions that visit a structure's slots.  pins_short is set
	 * while the running functions have the pins kept back for a stack of
	 * pins that cannot grow (heap_pins_short).
	 */
	size_t pin_peak;
	int pins_short;
	unsigned no_gc;
	struct wb_vector pin_globals;
	struct wb_vector pin_roots;
#endif

	/*
	 * The memory of the C library's that lost its owner while a function
	 * may still hold its address (vm_heap_free_later), and its bytes in
	 * all: it is freed at the end of the round, or with the heap.
	 */
	struct wb_vector later;
	size_t later_bytes;

#if VM_HEAP_NEW
	/* Whether the place that asks now may free fixed cells, and whether this heap is counted in agent->body_heaps or agent->due_heaps. */
	int release;
	int body_counted;
	int due_counted;

	/* What the space had counted when the process's counters were last brought up to it. */
	struct heap_counts counted;

	/*
	 * The cells with weak references that the running collection of the old
	 * cells reached (struct vm_weak_entry), whether it was refused memory for
	 * one of them, and what is done with each that is visited then
	 * (BRIDGE_WEAK_*, heap-bridge.c); and whether a round of asking them marked
	 * anything.
	 */
	struct wb_vector weak;
	int weak_lost;
	int weak_walk;
	int weak_any;

	/* How many realms an embedder owns (vm_realm_create), which it ends before the heap. */
	unsigned realms_owned;

	/* The old collections counted when stale_follows was last reset (vm_heap_followed). */
	uint64_t stale_olds;
#endif

#if VM_GC_TEST_STACK
	/*
	 * Only in the programs of the test of moving: how many callers are
	 * making a cell that is never to move whatever its type says
	 * (vm_heap_alloc_old), and whose stacks the heap was told to scan
	 * (vm_heap_set_stack_base): the one its tasks run on is the last, and
	 * those whose bases are to be put back are before it.
	 */
	unsigned test_making_fixed;
	unsigned test_stack_count;
	struct vm_test_stack test_stacks[VM_TEST_STACKS];

	/* The objects the test of replacing objects filled since it last looked at them (vm_heap_fill_stale), and how many there are. */
	struct vm_test_stale test_stales[VM_TEST_STALES];
	unsigned test_stale_count;
#endif
};

/* How deep the heap is lent (vm_heap_lend), wherever the heap has that. */
#if VM_HEAP_NEW
#define vm_heap_lent_depth(heap)	((heap)->space.lent)
#else
#define vm_heap_lent_depth(heap)	((heap)->lent)
#endif

/* The property key of a common name (VM_COMMON_KEY_*): no table probe and no allocation. */
static PORTABLE_ALWAYS_INLINE vm_value
vm_common_key(
	const struct vm_heap *heap,
	unsigned which)
{
	return vm_value_cell(heap->common_keys[which]);
}

/* The states of a generator (or of an async function's run). */
#define VM_GENERATOR_START		0U
#define VM_GENERATOR_SUSPENDED		1U
#define VM_GENERATOR_RUNNING		2U
#define VM_GENERATOR_DONE		3U
#define VM_GENERATOR_AWAITING_RETURN	4U

/* What a suspended run waits for: a yield (the value goes to the caller) or an await (a promise's settlement resumes it). */
#define VM_SUSPEND_YIELD		0U
#define VM_SUSPEND_AWAIT		1U

struct vm_async_request;

/* A managed Proxy keeps its target and handler alive until revocation clears both edges. */
struct vm_proxy {
	struct vm_object object;
	vm_value target;
	vm_value handler;
	/* Creation captures internal call/construct slots even after revocation clears object edges. */
	int callable;
	int constructor;
};

/*
 * The run of a generator or an async function between its steps: the
 * function, the this value, new.target and the argument count of its
 * frame, and the frame's registers while it is suspended.
 *
 * A generator object (VM_KIND_GENERATOR) holds one as its internal value;
 * an async function's is held by the reaction that resumes it and by its
 * frame while it runs.  registers holds a moving vm_generator_registers
 * cell of register_count values (the code's) allocated when the run first
 * suspends, or VM_VALUE_EMPTY before suspension and after the run ends;
 * pc is where the run goes on, and value_register and how_register are
 * the suspend instruction's registers that take what the resumption
 * brings.  promise is an async function's promise (undefined for a
 * generator).
 */
struct vm_generator {
	struct vm_cell cell;
	struct vm_function *function;
	vm_value this_value;
	vm_value new_target;
	vm_value argument_count;
	vm_value promise;
	vm_value registers;
	uint32_t register_count;
	uint32_t state;
	uint32_t pc;
	uint32_t value_register;
	uint32_t how_register;
	uint32_t direct_result; /* The suspension already supplied an iterator result, so the caller must preserve its identity. */
	uint32_t suspend_kind; /* VM_SUSPEND_*: what the last suspend instruction was. */
	struct vm_async_request *queue_first; /* An async generator's waiting requests, in the order they came. */
	struct vm_async_request *queue_last;
};

/*
 * The saved register array of a suspended generator or async function.
 *
 * count vm_value slots follow the header (vm_generator_registers_values).
 * raw is nonzero when the code stores untagged raw words in its registers
 * (VM_CODE_RAW), so tracing marks words pointing into cells instead of
 * visiting tagged values.
 */
struct vm_generator_registers {
	struct vm_cell cell;
	uint32_t count;
	uint32_t raw;
};

/* Reports the register slots following a generator register cell's header. */
static __inline vm_value *
vm_generator_registers_values(
	struct vm_generator_registers *regs)
{
	/* The register array immediately follows the header. */
	return (vm_value *)(void *)(regs + 1);
}

/*
 * A promise: an object with its state (VM_PROMISE_*), its value or reason
 * once settled, and the reactions waiting for it while it is pending, in
 * the order they came.  handled says a reaction was ever added (an
 * unhandled rejection is reported); resolved says the promise's own
 * resolution (vm_promise_resolve) has been decided, which a second one
 * does not change.
 */
struct vm_promise {
	struct vm_object object;
	uint32_t state;
	uint32_t handled;
	uint32_t resolved;
	/* The number of the window that told of the rejection as unhandled, or 0. */
	uint32_t reported;
	vm_value result;
	struct vm_promise_job *first;
	struct vm_promise_job *last;
};

/* The kinds of promise job. */
#define VM_JOB_REACTION			0U
#define VM_JOB_THENABLE			1U
#define VM_JOB_AWAIT			2U
#define VM_JOB_ASYNC_GEN_RETURN		3U
#define VM_JOB_ITER_UNWRAP		4U

/*
 * A job a promise queues, in a cell so the realm's queue holds it like a
 * callback.
 *
 * A reaction (VM_JOB_REACTION) is what then added: its two handlers and
 * the derived promise it settles (derived; resolve and reject are that
 * promise's resolving functions when a constructor other than Promise
 * made it, the empty value when the promise is settled directly, and
 * derived is undefined when nothing is settled).  An await
 * (VM_JOB_AWAIT) resumes generator with the settled value.  Both wait in
 * their promise's list (next) and are queued once it settles, with
 * rejected saying which way.  A thenable job (VM_JOB_THENABLE) resolves
 * derived by calling then (on_fulfilled) on the thenable (its argument).
 * An iterator unwrap job (VM_JOB_ITER_UNWRAP) settles derived with the
 * iterator result of an async-from-sync iterator: on_fulfilled holds the
 * synchronous iterator, done is the result's done, and closes says a
 * rejection closes the iterator first.
 *
 * incumbent is the realm of the script that added a job to its promise's
 * list (NULL for none), the incumbent of the job once it is queued.  It is
 * marked when the realm is managed; an unmanaged realm is destroyed only
 * just before its heap (the page's, the tool's), so it never outlives a job.
 * task_state is the heap's of that same moment, which the job runs with.
 */
struct vm_promise_job {
	struct vm_cell cell;
	struct vm_promise_job *next;
	uint32_t kind;
	uint32_t rejected;
	uint32_t done;
	uint32_t closes;
	vm_value on_fulfilled;
	vm_value on_rejected;
	vm_value derived;
	vm_value resolve;
	vm_value reject;
	struct vm_generator *generator;
	struct vm_realm *incumbent;
	vm_value task_state;
};

/*
 * Reports VM_TERMINATED when another thread asked the task that runs to
 * end, 0 otherwise.  The engine calls it where a script can run for long
 * (a loop's head, a function's entry), so the common case is one relaxed
 * load of a word nobody writes.
 */
static __inline int
vm_termination_poll(
	struct vm_heap *heap)
{
	struct vm_agent *agent;
	uint32_t asked;
	uint32_t task;
	int passed;

	/* Nobody asked: the task goes on. */
	agent = heap->agent;
	asked = portable_atomic_load(&agent->terminate, PORTABLE_RELAXED);
	if (asked == 0U)
		return 0;

	/* A task with a deadline ends at it. */
	if (agent->deadline_ns != 0U) {
		passed = vm_agent_deadline_passed(agent);
		if (passed)
			return VM_TERMINATED;
	}

	/* A request for another task (one that ended already) does not end this one. */
	task = portable_atomic_load(&agent->task, PORTABLE_RELAXED);
	if (asked != task)
		return 0;

	/* The task that runs is asked to end. */
	return VM_TERMINATED;
}

#if VM_HEAP_NEW
/*
 * Looks at a loop head or function entry when agent->terminate is not 0:
 * returns VM_TERMINATED when the task was asked to end or its deadline passed,
 * else runs an old collection when one is due and allowed, and clears LOOK.
 */
int vm_loop_look(struct vm_heap *heap);
#else
static __inline int
vm_loop_look(
	struct vm_heap *heap)
{
	return vm_termination_poll(heap);
}
#endif

/*
 * Tells whether an object stores its properties itself: neither a Proxy nor
 * an object with a native view of its properties answers for them.
 */
static __inline int
vm_cache_plain(
	const struct vm_object *object)
{
	/* The kind and the view are not part of the shape, so they are checked on every use. */
	if (object->kind == VM_KIND_PROXY || object->native_operations != NULL)
		return 0;

	/* A slot of a global object may hold a value made later, which only the general read makes. */
	if ((object->flags & VM_OBJECT_LAZY_SLOTS) != 0U)
		return 0;
	return 1;
}

/*
 * Tells whether a global object's own stored properties are what a read of
 * a string name finds: it is not a Proxy, and its native view, if any,
 * answers a name only when no stored property has it.
 */
static __inline int
vm_cache_global_plain(
	const struct vm_object *global)
{
	if (global->kind == VM_KIND_PROXY)
		return 0;
	if (global->native_operations == NULL)
		return 1;
	return (global->flags & VM_OBJECT_STRINGS_ORDINARY_FIRST) != 0U;
}

/* Whether every object that gets a property or an element is replaced, room or not: a test's, of the programs of the test of moving. */
#if VM_GC_TEST_STACK
#define vm_heap_grows_always(heap)	((heap)->grow_always)
void vm_heap_fill_stale(struct vm_heap *heap, const struct vm_cell *cell, vm_value *words, size_t count);
#else
#define vm_heap_grows_always(heap)	(0)
#endif

/*
 * What a shape begins with (vm/shape.c): slot_base is where the slots of its
 * objects begin, in bytes from the start of the cell.  remembered is set once
 * an inline cache has the shape's address, and never cleared: an own layout
 * so marked changes in a new cell, and the caches are made to forget it when
 * it dies.
 */
struct vm_shape_head {
	struct vm_cell cell;
	uint32_t slot_base;
	uint32_t remembered;
};

/* The shape of the stale objects (vm/shape.c). */
extern struct vm_shape vm_shape_stale;

/* Reports where the slots of a shape's objects begin. */
static __inline uint32_t
vm_shape_slot_base(
	const struct vm_shape *shape)
{
	/* The shape begins with its head. */
	return ((const struct vm_shape_head *)(const void *)shape)->slot_base;
}

/* Notes that an inline cache knows a shape by its address: its layout may not change any more. */
static __inline void
vm_shape_remember(
	struct vm_shape *shape)
{
	/* The shape begins with its head. */
	((struct vm_shape_head *)(void *)shape)->remembered = 1U;
}

/* Reports the slots of an object that is not stale; they end where its elements begin. */
static __inline vm_value *
vm_object_slots(
	const struct vm_object *object)
{
	/* The shape says where. */
	return (vm_value *)(uintptr_t)((const unsigned char *)object + vm_shape_slot_base(object->shape));
}

/* Reports where the value of the slot of a number is in the objects of a shape. */
static __inline struct vm_slot_at
vm_slot_at_number(
	const struct vm_shape *shape,
	uint32_t slot)
{
	struct vm_slot_at at;
	uint32_t base;

	/* The slots follow one another from where the shape says. */
	base = vm_shape_slot_base(shape);
	assert(slot <= (UINT32_MAX - base) / sizeof(vm_value));
	at.bytes = base + slot * (uint32_t)sizeof(vm_value);
	return at;
}

/* Reports the number of the slot at a place in the objects of a shape. */
static __inline uint32_t
vm_slot_number(
	const struct vm_shape *shape,
	struct vm_slot_at at)
{
	/* The slots follow one another from where the shape says. */
	return (at.bytes - vm_shape_slot_base(shape)) / (uint32_t)sizeof(vm_value);
}

/* Finds the slot at a place in an object, which has room for it. */
static __inline vm_value *
vm_object_slot_at(
	const struct vm_object *object,
	struct vm_slot_at at)
{
	/* The place is in the object's cell. */
	return (vm_value *)(uintptr_t)((const unsigned char *)object + at.bytes);
}

/* Tells whether an object has room for the slot at a place. */
static __inline int
vm_object_has_slot_at(
	const struct vm_object *object,
	struct vm_slot_at at)
{
	/* The slots end where the elements begin. */
	return at.bytes < object->elements_at;
}

/* Finds the slot an inline cache's entry names in the object that holds the property. */
static __inline vm_value *
vm_cache_slot(
	const struct vm_object *holder,
	const struct vm_inline_cache *cache)
{
	/* The entry remembers where the slot is. */
	return vm_object_slot_at(holder, cache->at);
}

#ifndef VM_SLOT_API
/*
 * The registration calls of the engine's own files, with the common case
 * written in place: a root or tracer is added to the end of its list when
 * the list has room and removed when it is the last one (a native
 * function drops what it registered in the reverse order).  Any other
 * case is the heap.c call, which does the same with the same result.
 */
static PORTABLE_ALWAYS_INLINE int
vm_heap_add_root_fast(
	struct vm_heap *heap,
	struct vm_cell **slot)
{
	struct vm_cell ***slots;

	/* A list with room takes the slot at its end. */
	if (heap->roots.count < heap->roots.capacity) {
		slots = heap->roots.items;
		slots[heap->roots.count] = slot;
		heap->roots.count++;
		return 0;
	}

	/* A full list grows in the general call. */
	return vm_heap_add_root(heap, slot);
}

static PORTABLE_ALWAYS_INLINE void
vm_heap_remove_root_fast(
	struct vm_heap *heap,
	struct vm_cell **slot)
{
	struct vm_cell ***slots;

	/* The last slot is dropped by shortening the list. */
	slots = heap->roots.items;
	if (heap->roots.count > 0 && slots[heap->roots.count - 1U] == slot) {
		heap->roots.count--;
		return;
	}

	/* Another slot is found by the general call. */
	vm_heap_remove_root(heap, slot);
}

static PORTABLE_ALWAYS_INLINE int
vm_heap_add_tracer_fast(
	struct vm_heap *heap,
	vm_tracer tracer,
	void *context)
{
	struct vm_tracer_entry *entries;

	/* A list with room takes the tracer at its end. */
	if (heap->tracers.count < heap->tracers.capacity) {
		entries = heap->tracers.items;
		entries[heap->tracers.count].tracer = tracer;
		entries[heap->tracers.count].context = context;
		heap->tracers.count++;
		return 0;
	}

	/* A full list grows in the general call. */
	return vm_heap_add_tracer(heap, tracer, context);
}

static PORTABLE_ALWAYS_INLINE void
vm_heap_remove_tracer_fast(
	struct vm_heap *heap,
	vm_tracer tracer,
	void *context)
{
	struct vm_tracer_entry *entries;
	size_t last;

	/* The last tracer is dropped by shortening the list. */
	entries = heap->tracers.items;
	last = heap->tracers.count;
	if (last > 0 && entries[last - 1U].tracer == tracer && entries[last - 1U].context == context) {
		heap->tracers.count--;
		return;
	}

	/* Another tracer is found by the general call. */
	vm_heap_remove_tracer(heap, tracer, context);
}
#endif

/*
 * Whether the calling thread is one heaps are lent to (agent.c): 0 or 1, each
 * thread's own.  Only vm_thread_set_borrower writes it; the collector asks it
 * before it begins anything on this thread, and tells the heap's threads apart
 * by its address.
 */
extern PORTABLE_THREAD_LOCAL int vm_borrower;

/* Counts a script entered on a borrower thread, or a collection such a thread would have begun, neither of which ever should be (agent.c). */
void vm_borrower_entry(void);
void vm_borrower_slipped(void);

/* Queues a microtask with an incumbent and a task state taken earlier (realm.c). */
int vm_enqueue_job_from(struct vm_realm *realm, vm_value callback, vm_value argument, struct vm_realm *incumbent, vm_value task_state);
/* Lends a realm the stack room kept back from scripts, or takes it back (realm.c). */
void vm_realm_headroom(struct vm_realm *realm, int on);
int vm_realm_stack_commit(struct vm_realm *realm, uint32_t need);

/* The interpreter's runs of generators (interpreter.c). */
int vm_interpret_start(struct vm_realm *realm, struct vm_function *function, vm_value this_value, const vm_value *args, unsigned count, struct vm_generator *generator, vm_value *result, int *suspended);
int vm_interpret_resume(struct vm_realm *realm, struct vm_generator *generator, vm_value value, int how, vm_value *result, int *suspended);
void vm_interpreter_trace_stack(struct vm_heap *heap, struct vm_realm *realm);
void vm_heap_followed(struct vm_heap *heap);
void vm_interpreter_follow(struct vm_heap *heap, vm_value old, vm_value newer);

/* Moves a foreign run's pending exception to the realm that entered it (function.c). */
void vm_transfer_exception(struct vm_realm *caller, struct vm_realm *callee, int status);
/* Calls an ordinary native of the calling frame's realm with arguments in the frame's registers (function.c). */
int vm_call_native_frame(struct vm_realm *realm, struct vm_function *function, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Constructs with an ordinary native of the calling frame's realm, new.target and arguments in the frame's registers (function.c). */
int vm_construct_native_frame(struct vm_realm *realm, struct vm_function *function, const vm_value *args, unsigned count, vm_value new_target, vm_value *result);

/* Visits what the natives that run in a realm keep (function.c). */
void vm_natives_trace(struct vm_heap *heap, struct vm_realm *realm);

/* Generators (generator.c). */
extern const struct vm_cell_type vm_generator_type;
struct vm_generator_registers *vm_generator_registers_alloc(struct vm_heap *heap, uint32_t count, int raw);
int vm_generator_continue(struct vm_realm *realm, struct vm_generator *generator, vm_value value, int how);

/* Promises (promise.c). */
int vm_promise_await(struct vm_realm *realm, vm_value value, struct vm_generator *generator, uint32_t kind);
int vm_async_generator_return(struct vm_realm *realm, struct vm_generator *generator, vm_value value, int rejected);
int vm_promise_unwrap_then(struct vm_realm *realm, vm_value promise, vm_value derived, vm_value iterator, int done, int closes);
int vm_async_unwrap_run(struct vm_realm *realm, struct vm_promise_job *job, vm_value argument);
void vm_promise_trace_rejections(struct vm_heap *heap, struct vm_realm *realm);

/* The agent's microtask queue (realm.c): made and released with the heap, marked with its roots, and a realm's list of rejections joins it. */
void vm_jobs_init(struct vm_heap *heap);
void vm_jobs_release(struct vm_heap *heap);
void vm_jobs_trace(struct vm_heap *heap);
int vm_jobs_add_rejection(struct vm_realm *realm, vm_value promise);
int vm_jobs_add_handled(struct vm_realm *realm, vm_value promise, uint32_t window);

/* Says which check failed and where, and ends the program (atom.c). */
void vm_heap_strings_unheld(const char *file, int line);

/* Checks, while several threads make strings in the heap (vm_heap_share_strings), that the turn is the calling one's. */
#define heap_strings_check(heap)	heap_strings_check_at((heap), __FILE__, __LINE__)

/* The check, for the place in the source that the message of a failure names. */
static __inline void
heap_strings_check_at(
	const struct vm_heap *heap,
	const char *file,
	int line)
{
	int held;

	/* One thread has the heap to itself. */
	if (heap->strings_held == NULL)
		return;

	/* Another thread may be changing the same lists now. */
	held = heap->strings_held();
	if (!held)
		vm_heap_strings_unheld(file, line);
}

/* The atom table (atom.c). */
size_t vm_atom_table_trace(struct vm_heap *heap, size_t from, size_t count);
void vm_atom_table_release(struct vm_heap *heap);

/* The slots C code keeps its values in (heap-pin.c): their tables, and the visit of each slot at a collection. */
int heap_pins_create(struct vm_heap *heap);
void heap_pins_destroy(struct vm_heap *heap);
void heap_pins_visit(struct vm_heap *heap);
int heap_pins_short(struct vm_heap *heap);
int vm_stack_look(struct vm_realm *realm);

/* Frees the memory vm_heap_free_later took (heap.c). */
void heap_later_free(struct vm_heap *heap);

/* The roots that are registered in the ways of the older heap (heap-bridge.c). */
#if VM_HEAP_NEW
void heap_bridge_roots(struct vm_visitor *visitor);
int heap_bridge_weak(struct vm_visitor *visitor);
void heap_bridge_weak_end(struct vm_visitor *visitor);
#endif

/* The references the cells held at the last collection, for the check of the barrier (heap-check.c). */
struct vm_heap_edges *vm_heap_edges_create(void);
void vm_heap_edges_destroy(struct vm_heap_edges *edges);
void vm_heap_edges_reset(struct vm_heap_edges *edges);
void vm_heap_edges_owner(struct vm_heap_edges *edges);
void vm_heap_edges_add(struct vm_heap_edges *edges, const struct vm_cell *target);
size_t vm_heap_edges_settle(struct vm_heap_edges *edges, const struct vm_cell *owner, const struct vm_cell **gained, size_t room);
void vm_heap_edges_end(struct vm_heap_edges *edges);

/* Compiles a model into a stub without checking it, for who checked it (code.c). */
int vm_code_fill_checked(struct vm_heap *heap, struct vm_code *stub, const struct vm_code *model);

/* Tells whether a cell is a shape (shape.c). */
int vm_cell_is_shape(const struct vm_cell *cell);

/* Takes the shapes that a marking did not reach out of the transitions (shape.c) and the inline caches (code.c) that have their addresses. */
#if VM_HEAP_NEW
void vm_shapes_prune(struct vm_heap *heap);
void vm_code_forget_shapes(const struct heap_space *space, struct vm_code *code);
#endif

/* Tells the heap the bytes that a cell of the engine's own keeps outside it, the change from *told (code.c). */
void vm_heap_tell_own(struct vm_heap *heap, enum wb_stat stat, size_t *told, size_t now);

/* Adds what the global variable caches counted to the process's counters (access.c). */
void vm_global_ic_flush(struct vm_heap *heap);

/* Throws the TypeError of reading (write 0) or writing a property of undefined or null, naming the key as V8 does (access.c). */
int vm_throw_nullish_access(struct vm_realm *realm, vm_value base, vm_value key, int write);

/* Strings (string.c). */
size_t vm_heap_cell_size(size_t size);
struct vm_string *vm_string_from_latin1_old(struct vm_heap *heap, const unsigned char *bytes, size_t length);
struct vm_string *vm_string_from_units_old(struct vm_heap *heap, const uint16_t *units, size_t length);
unsigned char *vm_string_latin1_mutable(struct vm_string *string);
uint16_t *vm_string_units_mutable(struct vm_string *string);

/*
 * Tells whether the C stack has room for one more nested native step, which
 * every way from C into a script, a native or a Proxy's trap asks before it
 * goes on.
 *
 * It is the one bound of such nesting.  Returns 0 when there is room, and
 * VM_THROWN with a RangeError when there is none (vm_stack_look).
 * The frame address and the stack base are only subtracted, to give a count of
 * bytes: nothing is read from memory at either address.
 */
static PORTABLE_ALWAYS_INLINE int
vm_stack_step(
	struct vm_realm *realm)
{
	const struct vm_heap *heap;
	size_t used;
	int status;

	/* Within the budget, on a stack that grows down from the base: nothing more to look at. */
	heap = realm->heap;
	used = (size_t)((uintptr_t)heap->stack_base - (uintptr_t)PORTABLE_FRAME_ADDRESS());
	if (used <= heap->stack_budget)
		return 0;

	/* Any other case is looked at. */
	status = vm_stack_look(realm);
	return status;
}

#endif
