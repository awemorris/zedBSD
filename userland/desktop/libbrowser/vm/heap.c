/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The garbage-collected heap: cells in 64 KiB blocks of one size each, or
 * in an allocation of their own when large; mark and sweep of the old
 * cells, and copying minor collections of the young ones.
 *
 * A collection marks from the atoms, the registered root slots and
 * tracers, and every word of the C stack between the collector and the
 * stack base that points into a live cell; then it traces the marked cells
 * through their types and sweeps the unmarked ones onto the free lists.
 * A cell a stack word points into is pinned (never moved), so a pointer the
 * collector only guessed at costs nothing but a cell kept a little longer.
 *
 * The blocks of cells whose finalize may wait (VM_CELL_LAZY_SWEEP, or no
 * finalize at all) are not swept by the collection: their dead cells are
 * finalized when an allocation takes the block, when the heap is idle
 * (vm_heap_idle_sweep), or just before the next collection marks.
 *
 * The memory that cells own outside the heap is told of (vm_heap_external):
 * it brings the next collection nearer as cells do, and is no part of the
 * limit.  What an object gives up while a function may still hold its address
 * is freed at the end of the round of the program's loop
 * (vm_heap_free_later, vm_pin_round_end).
 *
 * A collection may move a cell that it reached only through slots it was
 * given (vm_heap_visit): it marks first, with every cell reached by value
 * or by a stack word pinned, then copies the cells it moves, leaving each
 * old place forwarded to the new one, and then traces again from the roots
 * and through every live cell, writing the new addresses into the slots
 * (the phases of struct vm_heap_head).  The test of moving
 * (vm_heap_set_move_stress) moves every such cell at every collection.
 *
 * Two more tests go with it, each asked for on its own (heap_parse_move):
 * the dead cells' places are poisoned and kept out of use for some
 * collections (VM_GC_MOVE_DEAD), and the words of the C stack keep no cell of
 * the kinds named (VM_GC_MOVE_STACK), so that a cell only an unregistered
 * local refers to dies and the local finds the poison.  The second takes
 * live cells from code that is right without it, so it is only in a program
 * built with VM_GC_TEST_STACK, as some test programs are.  In such a program
 * the test of moving also collects where C code is to expect it, and nowhere
 * else: at the allocation of a cell that may move and where the slots of an
 * object or the entries of a table grow (VM_HEAP_GROW_POINT), but not at the
 * allocation of one that is never to move, which it does not move either
 * (VM_CELL_FIXED).  And a place that may collect in a stretch of code that
 * must not (vm_no_gc_begin) ends the program, with the test or without.
 *
 * A heap makes every cell old unless the environment asks for young cells
 * (VM_GC_YOUNG, see heap_parse_young): then there is no minor collection, the
 * write barrier rests, and what is only about young cells (VM_GC_TENURE,
 * VM_GC_MINOR_EVERY, VM_GC_PIN, VM_GC_FAIL_PROMOTE and their functions) has no
 * effect; VM_GC_VERIFY and VM_GC_MOVE work on the major collections.
 *
 * With young cells, those that may move are made young: in Eden, the blocks of
 * a pool taken at the first young cell (VM_ROLE_*).  When Eden has no block left, a
 * minor collection marks the young cells the roots, every tracer, the
 * cells traced whole and the old cells in dirty cards (the write barrier's)
 * reach, copies the live ones into the survivor space (aging them) or among
 * the old cells (from the age at which the survivors would fill more than
 * half of it), fixes the slots, and frees the young blocks.  A pinned cell
 * does not move: it stays young where it is, the rest of its block is
 * emptied, and new cells are made in the room around it.  A major
 * collection first makes every young cell old that may move, and frees the
 * others when they are dead.  A heap that finds no memory for the pool makes
 * every cell old, and tries again at the first major collection after a
 * while (longer after each failure).
 *
 * A heap told to choose (young_from, VM_GC_YOUNG only) makes young cells only while they pay:
 * it starts at a major collection that leaves enough live bytes, and after
 * every few minor collections compares the time they took with the time the
 * major collections would have taken for the bytes that did not become old.
 * When they took longer, it stops for a while (longer after each failure).
 * While it is stopped the write barrier rests, and the next major collection
 * dirties the cards of the old cells that still refer to a young one.
 */

#include "vm/internal.h"
#include "vm/heap-part.h"
#include "vm/bytecode.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Under the address sanitizer a local whose address is taken may live in a
 * fake frame outside the C stack (to find a use after return); the real
 * frame keeps the fake frame's address, so the stack scan follows it there.
 * The sanitizer also stops the program at a poisoned place (heap_guard_poison).
 */
#if defined(__SANITIZE_ADDRESS__)
#define HEAP_FAKE_FRAMES	1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define HEAP_FAKE_FRAMES	1
#endif
#endif
#if defined(PORTABLE_MSVC) && defined(HEAP_FAKE_FRAMES)
#undef HEAP_FAKE_FRAMES
#endif
#ifndef HEAP_FAKE_FRAMES
#define HEAP_FAKE_FRAMES	0
#endif
#if HEAP_FAKE_FRAMES
#include <sanitizer/asan_interface.h>
#endif

#if defined(__clang__) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2
/*
 * Where an 8-byte atomic is not lock-free (i386), the C library's runtime
 * serializes an agent's task word (since) under a lock.  Clang notes that
 * such an operation is slower than a lock-free one, which that target
 * accepts.  The word stays within this process.
 */
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/* The most physical memory of a machine whose heaps start with VM_HEAP_LEAST_SMALL. */
#define HEAP_SMALL_MEMORY	((uint64_t)2U * 1024U * 1024U * 1024U)

/* The bytes outside the heap put the next collection off by this many times the least at most (heap_due_bytes). */
#define HEAP_EXTERNAL_LEASTS	2U

/* The most bytes that wait for the end of a round to be freed (vm_heap_free_later): a script that runs for long gives up no more to it. */
#define HEAP_LATER_MAX		(64U * 1024U * 1024U)

/* The size of the block-address set when the first block arrives. */
#define HEAP_BLOCK_SET_MIN	64U

/* The slots of the atom table marked between two looks at the clock. */
#define HEAP_ATOM_STEP		256U

/* The rounds of weak cells a collection runs before it indexes the ephemerons it waits on. */
#define HEAP_WEAK_ROUNDS	2U

/* What vm_heap_add_weak does with a cell: puts it in the list, or, while the marked cells are walked because the list had no memory, has it visited or cleared at once. */
#define HEAP_WEAK_LIST		0
#define HEAP_WEAK_VISIT		1
#define HEAP_WEAK_CLEAR		2

/* The references gained by one cell that the check of the barrier looks at. */
#define HEAP_GAINED_MAX		64U

/* The most ephemerons an index holds, so that an index into it fits in 32 bits with room for its chains. */
#define HEAP_EPHEMERON_MAX	(0x40000000U)

/* The byte the test of moving fills the old places of the cells it moved with, and the one it fills the dead cells with. */
#define HEAP_POISON		0xDBU
#define HEAP_POISON_DEAD	0xDDU

/* Set in the type a poisoned place keeps (heap_moved.was) when its cell died there rather than moved. */
#define HEAP_WAS_DEAD		((uintptr_t)1U)

#if VM_GC_TEST_STACK
/*
 * The kinds of cells the words of the C stack do not keep in the test of
 * moving (VM_GC_MOVE_STACK, a sum): the script's own but for its strings, the
 * cells that are never to move (VM_CELL_FIXED, VM_CELL_PRETENURE, an atom, a
 * string made to stay), and the script's strings.
 */
#define HEAP_BLIND_SCRIPT	0x1U
#define HEAP_BLIND_FIXED	0x2U
#define HEAP_BLIND_STRING	0x4U
#define HEAP_BLIND_ALL		(HEAP_BLIND_SCRIPT | HEAP_BLIND_FIXED | HEAP_BLIND_STRING)
#endif

/* Eight clean cards read as one word. */
#define HEAP_CARDS_ALL_CLEAN	0xFFFFFFFFFFFFFFFFULL

/* The share of a survivor space the young cells that stay young may fill before the younger ages are made old (per cent). */
#define HEAP_SURVIVOR_TARGET	50U

/* The minor collections after which a heap told to choose judges whether its young cells pay, and how long a heap waits after the first failed trial, or the first pool it finds no memory for, and at most (each waits twice as long as the last), in microseconds. */
#define HEAP_TRIAL_MINORS	4U
#define HEAP_TRIAL_WAIT		(1000 * 1000)
#define HEAP_TRIAL_WAIT_MAX	(64 * 1000 * 1000)

/*
 * The sizes of the small cells, smallest first.
 *
 * Every size is a multiple of the cell alignment.  The steps widen as the
 * sizes grow so a cell wastes at most about a quarter of its size.
 */
static const uint32_t heap_class_sizes[VM_SIZE_CLASSES] = {
	16, 32, 48, 64, 80, 96, 112, 128, 144, 160, 176, 192, 208, 224, 240, 256,
	320, 384, 448, 512, 640, 768, 896, 1024, 1280, 1536, 2048, 3072, 4096
};

/* A cell a collection moved, until it ends (struct vm_forwarded): nothing to trace or finalize. */
const struct vm_cell_type vm_forwarded_type = {
	"forwarded", NULL, NULL, 0
};

/* The old place of a cell the test of moving moved, poisoned until the next collection frees it, with the type the cell had. */
static const struct vm_cell_type heap_moved_type = {
	"moved", NULL, NULL, 0
};
struct heap_moved {
	struct vm_cell cell;
	const struct vm_cell_type *was;
};

/* Whether the calling thread is one heaps are lent to (vm_thread_set_borrower): each thread's own. */
static PORTABLE_THREAD_LOCAL int heap_borrower;

/* How many times a borrower entered a script or would have collected, in the process (atomic). */
static unsigned long heap_borrower_slips;

/*
 * The number the last task of any agent got (vm_agent_task_begin, atomic):
 * one count for the process, so that a number names one task of every
 * agent's and a thread that asks a task to end through a view reaches only
 * the agent that runs it.
 */
static uint32_t heap_task_last;

static int heap_size_class(size_t size, unsigned *size_class);
static void heap_unit_noted(struct vm_agent *agent);
static int heap_add_block(struct vm_heap *heap, unsigned size_class, unsigned eager);
static int heap_block_set_insert(struct vm_heap *heap, struct vm_block *block);
static int heap_rebuild_block_set(struct vm_heap *heap);
static void *heap_alloc_large(struct vm_heap *heap, const struct vm_cell_type *type, size_t size);
static void heap_note_range(struct vm_heap *heap, uintptr_t start, uintptr_t end);
static void heap_scan_range(struct vm_heap *heap, const unsigned char *low, const unsigned char *high);
#if HEAP_FAKE_FRAMES
static void heap_scan_fake_frame(struct vm_heap *heap, void *fake_stack, uintptr_t word, const unsigned char *low, const unsigned char *high);
#endif
static void heap_sweep_blocks(struct vm_heap *heap);
static void heap_sweep_large(struct vm_heap *heap);
static void heap_finalize_dead(struct vm_heap *heap, struct vm_block *block);
static void heap_chain_free(struct vm_heap *heap, struct vm_block *block);
static void heap_sweep_unswept(struct vm_heap *heap, struct vm_block *block);
static void heap_release_empty(struct vm_heap *heap);
static void heap_card_dirty_new(struct vm_heap *heap, struct vm_cell *cell);
static void heap_verify(struct vm_heap *heap);
static int heap_verify_skips(const struct vm_heap *heap, const struct vm_cell *cell);
static void heap_verify_marked(const struct vm_heap *heap, const struct vm_block *block, const struct vm_cell *cell);
static void heap_poison_free(struct vm_block *block);
static void heap_verify_target(struct vm_heap *heap, const struct vm_cell *target, int allocated);
static void heap_verify_violation(struct vm_heap *heap, const struct vm_cell *target, const char *relation);
static void heap_verify_edges(struct vm_heap *heap);
static void heap_verify_edges_cell(struct vm_heap *heap, struct vm_cell *cell, int marked, uint8_t card);
static void heap_verify_edges_add(struct vm_heap *heap, struct vm_cell *target);
static struct vm_cell *heap_fix_cell(struct vm_heap *heap, struct vm_cell *cell);
static void heap_move_marked(struct vm_heap *heap);
static int heap_movable(const struct vm_heap *heap, const struct vm_cell *cell);
static struct vm_cell *heap_take_cell(struct vm_heap *heap, unsigned size_class, unsigned eager);
static void heap_fix_roots(struct vm_heap *heap);
static size_t heap_trace_queued(struct vm_heap *heap);
static int heap_trace_lost(struct vm_heap *heap);
static int heap_trace_live(struct vm_heap *heap);
static int heap_trace_block(struct vm_heap *heap, struct vm_block *block);
static int heap_trace_again(struct vm_heap *heap, struct vm_cell *cell);
static void heap_poison_moved(struct vm_heap *heap);
static void heap_poison_dead(struct vm_heap *heap);
static void heap_poison_cell(struct vm_heap *heap, struct vm_cell *cell, size_t size);
#if HEAP_FAKE_FRAMES
static void heap_guard_poison(struct vm_heap *heap, int on);
#endif
static void heap_parse_move(struct vm_heap *heap);
static int heap_parse_count(const char *name, size_t *count);
#if VM_GC_TEST_STACK
static int heap_stack_blind(struct vm_heap *heap, uintptr_t word);
static int heap_test_alloc(struct vm_heap *heap, const struct vm_cell_type *type);
static void heap_test_point(const struct vm_heap *heap);
static void heap_test_stack(struct vm_heap *heap, const void *base);
static void heap_test_thread(const struct vm_heap *heap);
static void heap_refuse_move(void);
#endif
static int heap_stack_look(struct vm_realm *realm, size_t used);
static int heap_clear_pins(struct vm_heap *heap);
static int heap_alloc_pins(struct vm_block *block);
static void heap_free_pins(struct vm_block *block);
PORTABLE_NORETURN static void heap_report_stale(const struct vm_heap *heap, const struct vm_cell *cell, const char *what);
static size_t heap_choose_least(void);
static size_t heap_due_bytes(const struct vm_heap *heap);
static void heap_collect_at(struct vm_heap *heap, size_t bytes);
static void heap_reach_all(struct vm_heap *heap);
static void heap_remember(struct vm_heap *heap, const struct vm_cell *owner);
static void heap_dirty_block(struct vm_heap *heap, struct vm_block *block);
static void heap_dirty_large(struct vm_heap *heap, struct vm_large *large);
static uint32_t heap_count_bits(const uint8_t *bits, uint32_t count);
static void heap_young_start(struct vm_heap *heap);
static void heap_young_stop(struct vm_heap *heap);
static void heap_young_judge(struct vm_heap *heap, size_t made, int64_t elapsed);
static void heap_parse_young(struct vm_heap *heap, const char *text);
static int heap_pool_create(struct vm_heap *heap);
static struct vm_block *heap_pool_take(struct vm_heap *heap, uint32_t role, unsigned size_class);
static void heap_pool_release(struct vm_heap *heap, struct vm_block *block);
static struct vm_cell *heap_alloc_young(struct vm_heap *heap, const struct vm_cell_type *type, unsigned size_class);
static struct vm_block *heap_eden_block(struct vm_heap *heap, unsigned size_class);
static struct vm_cell *heap_young_cell(struct vm_block *block, unsigned age);
static unsigned heap_tenure_threshold(const struct vm_heap *heap);
static void heap_minor_cards(struct vm_heap *heap);
static void heap_minor_roots(struct vm_heap *heap, int fixing);
static struct vm_cell *heap_to_cell(struct vm_heap *heap, unsigned size_class, unsigned age);
static int heap_minor_pin_test(struct vm_heap *heap);
static void heap_minor_evacuate(struct vm_heap *heap);
static struct vm_cell *heap_minor_target(struct vm_heap *heap, const struct vm_block *block, const struct vm_cell *cell, unsigned age);
static void heap_minor_fix_promoted(struct vm_heap *heap);
static void heap_minor_fix_to(struct vm_heap *heap);
static void heap_minor_finish(struct vm_heap *heap);
static void heap_verify_young(struct vm_heap *heap);
static void heap_verify_pool(struct vm_heap *heap);
static void heap_minor(struct vm_heap *heap, int promote_all);
static void heap_sweep_young(struct vm_heap *heap);
static size_t heap_young_settle(struct vm_heap *heap);

/* The names of the common keys, in the order of VM_COMMON_KEY_*. */
static const char *const heap_common_key_names[VM_COMMON_KEY_COUNT] = {
	"index", "input", "groups",
	"length", "prototype", "constructor", "name", "value", "done", "next", "then", "toString", "valueOf",
	"lastIndex", "exec", "flags", "hasIndices", "global", "ignoreCase", "multiline", "dotAll", "unicode", "unicodeSets", "sticky",
	"enumerable", "configurable", "writable", "get", "set"
};

/*
 * Creates an empty heap.
 *
 * limit caps the bytes the live cells may take; an allocation that would
 * pass it after a collection fails.  Zero means no limit.
 */
int
vm_heap_create(
	struct vm_heap **heap,
	size_t limit)
{
	struct vm_heap *created;
	const char *verify;
	unsigned index;
	size_t every;
	int mode;
	int error;

	/* Allocates the heap's record. */
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	/* Starts with no cells, the smallest threshold and empty root lists. */
	heap_reach_all(created);
	created->least_bytes = heap_choose_least();
	heap_collect_at(created, created->least_bytes);
	created->limit = limit;
	vm_agent_init(&created->own_agent);
	created->agent = &created->own_agent;
	created->lowest = (uintptr_t)-1;
	created->highest = 0;
	wb_vector_init(&created->roots, sizeof(struct vm_cell **));
	wb_vector_init(&created->tracers, sizeof(struct vm_tracer_entry));
	wb_vector_init(&created->always, sizeof(struct vm_cell *));
	wb_vector_init(&created->weak, sizeof(struct vm_weak_entry));
	wb_vector_init(&created->moved, sizeof(struct vm_cell *));
	wb_vector_init(&created->promoted, sizeof(struct vm_cell *));
	wb_vector_init(&created->later, sizeof(void *));
	created->eden_budget = VM_YOUNG_EDEN_SMALL;
	created->survivor_budget = VM_YOUNG_SURVIVOR_SMALL;
	created->young_none = 1;
	created->young_off = 1;
	created->tenure_max = VM_AGE_MAX;
	created->young_wait = HEAP_TRIAL_WAIT;
	created->pin_seed = 0x9E3779B9U;
	vm_jobs_init(created);

	/* The compilers' part, before anything can fail (a failure destroys the heap as it is). */
	vm_jit_heap_init(created);

	/* The mark stack, made now so that no collection is without one. */
	created->mark_items = malloc(HEAP_MARK_STACK_MIN * sizeof(*created->mark_items));
	if (created->mark_items == NULL) {
		vm_heap_destroy(created);
		return ENOMEM;
	}

	/* How many cells it has room for. */
	created->mark_capacity = HEAP_MARK_STACK_MIN;

	/* The tables of the slots C code keeps its values in. */
	error = heap_pins_create(created);
	if (error != 0) {
		vm_heap_destroy(created);
		return error;
	}

	/* The root shape, made now so that giving a new object its shape never allocates (no collection between an object's allocation and its first stores). */
	if (vm_shape_root(created) == NULL) {
		vm_heap_destroy(created);
		return ENOMEM;
	}

	/* The check of the write barrier, when the environment asks for it: it trusts the cards from the start. */
	verify = getenv("VM_GC_VERIFY");
	if (verify != NULL && verify[0] != '\0' && strcmp(verify, "0") != 0) {
		mode = VM_GC_VERIFY_ABORT;
		if (strcmp(verify, "2") == 0)
			mode = VM_GC_VERIFY_REPORT;
		every = 0;
		verify = getenv("VM_GC_VERIFY_EVERY");
		if (verify != NULL)
			every = (size_t)strtoul(verify, NULL, 10);
		vm_heap_set_verify(created, mode, every);
		created->verify_armed = 1;

		/* The check of every reference gained, when it is asked for with it. */
		verify = getenv("VM_GC_VERIFY_EDGES");
		if (verify != NULL && verify[0] != '\0' && strcmp(verify, "0") != 0) {
			error = vm_heap_set_verify_edges(created);
			if (error != 0) {
				vm_heap_destroy(created);
				return error;
			}
		}
	}

	/* The test of moving, when the environment asks for it: every collection moves what it may. */
	verify = getenv("VM_GC_MOVE");
	if (verify != NULL && verify[0] != '\0' && strcmp(verify, "0") != 0) {
		every = 0;
		(void)heap_parse_count("VM_GC_MOVE_EVERY", &every);
		vm_heap_set_move_stress(created, 1, every);
		heap_parse_move(created);
	}

#if VM_GC_TEST_STACK
	/* A test program that names what goes with that test and not the test itself would test nothing. */
	if (!created->move_stress)
		heap_refuse_move();
#endif

	/* The young cells, which only the environment turns on, over the sizes the embedder sets (vm_heap_set_young): none (not set, or 0), or the blocks of Eden and of each survivor space ("eden,survivor"). */
	verify = getenv("VM_GC_YOUNG");
	if (verify != NULL && verify[0] != '\0')
		heap_parse_young(created, verify);

	/* The tests of the young cells: a minor collection every so many young cells, copies to the old cells that fail, blocks taken as pinned, the oldest age.  Without young cells (VM_GC_YOUNG not set) none has an effect. */
	verify = getenv("VM_GC_MINOR_EVERY");
	if (verify != NULL)
		created->minor_every = (size_t)strtoul(verify, NULL, 10);
	created->minor_countdown = created->minor_every;
	verify = getenv("VM_GC_FAIL_PROMOTE");
	if (verify != NULL)
		created->fail_promote = (size_t)strtoul(verify, NULL, 10);
	verify = getenv("VM_GC_PIN");
	if (verify != NULL)
		created->pin_permille = (unsigned)strtoul(verify, NULL, 10);
	verify = getenv("VM_GC_TENURE");
	if (verify != NULL)
		vm_heap_set_tenure(created, (unsigned)strtoul(verify, NULL, 10));

	/* Makes the atoms of the common keys, which the atom table then keeps for the heap's life. */
	for (index = 0; index < VM_COMMON_KEY_COUNT; index++) {
		created->common_keys[index] = vm_atom_from_ascii(created, heap_common_key_names[index]);
		if (created->common_keys[index] == NULL) {
			vm_heap_destroy(created);
			return ENOMEM;
		}
	}

	/* Succeeded: the heap is ready for its first cell. */
	*heap = created;
	return 0;
}

/*
 * The key of a common name, for the code outside the vm directory.
 */
vm_value
vm_common_key_get(
	struct vm_heap *heap,
	unsigned which)
{
	return vm_common_key(heap, which);
}

/*
 * Destroys a heap and every cell in it, finalizing each.
 */
void
vm_heap_destroy(
	struct vm_heap *heap)
{
	struct vm_lazy_layout *layout;
	struct vm_lazy_layout *next_layout;
	struct vm_block *block;
	struct vm_block *next;
	struct vm_cell *cell;
	uint32_t index;
	size_t item;
	int in_use;

	/* A NULL heap is nothing to destroy. */
	if (heap == NULL)
		return;

#if HEAP_FAKE_FRAMES
	/* The loops below read the poisoned places. */
	if (heap->move_dead != 0U)
		heap_guard_poison(heap, 0);
#endif

	/* Finalizes and frees the blocks of small cells. */
	block = heap->blocks;
	while (block != NULL) {
		next = block->next;
		for (index = 0; index < block->cell_count; index++) {
			/* Only a cell in use has anything to finalize. */
			in_use = heap_bit(block->allocated, index);
			if (!in_use)
				continue;

			/* Lets the cell's type free what it owns. */
			cell = (struct vm_cell *)heap_block_cell(block, index);
			if (cell->type != NULL && cell->type->finalize != NULL)
				cell->type->finalize(heap, cell);
		}

		/* Returns the block to the system. */
		heap_free_pins(block);
		wb_os_aligned_free(block);
		wb_stats_memory_add(WB_MEMORY_JS, -(int64_t)VM_BLOCK_SIZE);
		block = next;
	}

	/* Finalizes the cells of the young pool's blocks, and frees the pool. */
	if (heap->pool_count != 0U) {
		for (item = 0; item < heap->pool_count; item++) {
			block = heap_pool_block(heap, (uint32_t)item);
			if (block->role == VM_ROLE_FREE)
				continue;
			for (index = 0; index < block->cell_count; index++) {
				in_use = heap_bit(block->allocated, index);
				if (!in_use)
					continue;
				cell = (struct vm_cell *)heap_block_cell(block, index);
				if (cell->type != NULL && cell->type->finalize != NULL)
					cell->type->finalize(heap, cell);
			}
		}
		wb_os_aligned_free((void *)heap->young_base);
		wb_stats_memory_add(WB_MEMORY_JS, -(int64_t)heap->young_size);
	}

	/* Finalizes and frees the large cells. */
	for (item = 0; item < heap->large_count; item++) {
		cell = heap_large_cell(heap->large[item]);
		if (cell->type != NULL && cell->type->finalize != NULL)
			cell->type->finalize(heap, cell);

		/* Returns the cell's allocation to the system. */
		wb_stats_memory_add(WB_MEMORY_JS, -(int64_t)(HEAP_LARGE_HEADER + heap->large[item]->size));
		wb_os_aligned_free(heap->large[item]);
	}

	/* What the global variable caches counted since the last entry from C is added. */
	vm_global_ic_flush(heap);

	/* The compilers' part goes, after every code unit's state went with its cell. */
	vm_jit_heap_release(heap);

	/* The heap's last live bytes leave the process's sum. */
	wb_stats_add(WB_STAT_JS_LIVE_BYTES, -(int64_t)heap->stats_live_bytes);

	/* Frees the tables and the record. */
	vm_heap_edges_destroy(heap->edges);
	vm_atom_table_release(heap);
	free(heap->large);
	free(heap->block_set);
	wb_vector_release(&heap->roots);
	wb_vector_release(&heap->tracers);
	heap_pins_destroy(heap);
	wb_vector_release(&heap->always);
	free(heap->mark_items);
	wb_vector_release(&heap->weak);
	wb_vector_release(&heap->moved);
	wb_vector_release(&heap->promoted);
	heap_later_free(heap);
	wb_vector_release(&heap->later);
	heap_ephemeron_release(heap);
	vm_jobs_release(heap);
	for (layout = heap->lazy_layouts; layout != NULL; layout = next_layout) {
		next_layout = layout->next;
		free(layout);
	}
	free(heap);
}

/*
 * Records where the C stack the collector scans ends.
 *
 * base is the frame address (PORTABLE_FRAME_ADDRESS()) of the outermost
 * function below which cells are held: main, or a thread's start function.  The
 * address of one of that function's variables is not enough, because the
 * compiler may place its other variables above it.  The frame address
 * bounds only the frames that function calls, though: Win64's compilers
 * point it into the function's own frame rather than at its top, so that
 * function holds its cells in the functions it calls, not in its own
 * variables.  Without a base the stack is not scanned, and only roots and
 * tracers keep cells alive.
 */
void
vm_heap_set_stack_base(
	struct vm_heap *heap,
	const void *base)
{
	/* Remembers the base for every later collection. */
	heap->stack_base = base;

#if VM_GC_TEST_STACK
	/* The heap's tasks run on the thread this stack is of from now on. */
	heap_test_stack(heap, base);
#endif
}

/*
 * Reports the stack base the heap scans to now (vm_heap_set_stack_base),
 * so that a thread that runs the heap's tasks for a while can put back the
 * one it replaced.
 */
const void *
vm_heap_stack_base(
	const struct vm_heap *heap)
{
	/* The base set last. */
	return heap->stack_base;
}

/*
 * How much of the C stack, from the base the collector scans to, nested
 * native work may use: half of a script thread's (8 MiB), a quarter where
 * the address space is 32-bit (2 MiB).  The rest is for the recursions
 * bounded by count (the parser, JSON, regular expressions) and the
 * collector.  A thread running scripts on its own stack gets 8 MiB (2 MiB
 * on 32-bit); the main thread's default is 8 MiB.
 */
#define HEAP_STACK_BUDGET_64	(4U * 1024U * 1024U)
#define HEAP_STACK_BUDGET_32	(512U * 1024U)

/* The C stack past the budget that a realm with its headroom may use (vm_realm_headroom). */
#define HEAP_STACK_RESERVE_64	(512U * 1024U)
#define HEAP_STACK_RESERVE_32	(64U * 1024U)

/*
 * The memory outside the heap that one cell takes from which on the C stack
 * is cleared of what may still point at it, and how many calls clear it: the
 * calls that follow use the new object, and leave it there again.
 */
#define HEAP_STALE_BYTES	(256U * 1024U)
#define HEAP_STALE_CALLS	16U

/*
 * Tells whether the C stack has room for one more nested native step.
 *
 * Returns 0 when it has (or when no stack base is known), and VM_THROWN
 * with a RangeError when the distance from the heap's stack base is past
 * the budget, or when the pins of the running functions have no more room.
 */
PORTABLE_NOINLINE int
vm_stack_check(
	struct vm_realm *realm)
{
	uintptr_t here;
	uintptr_t base;
	size_t used;

	/* Without a base nothing can be measured. */
	if (realm->heap->stack_base == NULL)
		return 0;

	/* Lent work runs on another thread's stack: its depth is not compared with this heap's base. */
	if (realm->heap->lent != 0U || heap_borrower)
		return 0;

	/* The distance from the base, whichever way the stack grows. */
	here = (uintptr_t)PORTABLE_FRAME_ADDRESS();
	base = (uintptr_t)realm->heap->stack_base;
	used = (size_t)(base - here);
	if (here > base)
		used = (size_t)(here - base);

	/* Within the budget, which is 0 when there is more to look at. */
	if (used <= realm->heap->stack_budget)
		return 0;

	/* The headroom, the pins or the heap's first check: 0, or what is thrown. */
	return heap_stack_look(realm, used);
}

/*
 * Allocates a cell of size bytes of the given type, cleared to zero.
 *
 * May collect first.  Returns NULL when memory runs out or the live bytes
 * would pass the heap's limit.  size includes the cell header.
 */
void *
vm_heap_alloc(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	size_t size)
{
	struct vm_block *block;
	struct vm_cell *cell;
	unsigned size_class;
	void **free_list;
	uint32_t index;
	unsigned eager;
	int collects;
	int small;
	int error;

	assert(!heap->collecting);
	assert(size >= sizeof(struct vm_cell));

	/* Any allocation may collect, but in the test of moving that of a cell that is never to move, which is made old too. */
	collects = 1;
#if VM_GC_TEST_STACK
	collects = heap_test_alloc(heap, type);
#endif

	/* Collects when enough has been allocated since the last collection (not while the heap is lent: the cells may be held by the other thread). */
	if (heap->allocated_since >= heap->threshold && heap->lent == 0U && collects)
		vm_heap_collect(heap);

	/* Refuses a cell that would take the live bytes past the limit. */
	if (heap->limit != 0 && heap->live_bytes + size > heap->limit) {
		if (heap->lent == 0U && collects)
			vm_heap_collect(heap);

		/* Still past it: what the embedder keeps of its own is let go of, and the heap collects again. */
		if (heap->live_bytes + size > heap->limit && heap->pressure != NULL && heap->lent == 0U && !heap_borrower && collects) {
			heap->pressure(heap->pressure_context);
			vm_heap_collect(heap);
		}
		if (heap->live_bytes + size > heap->limit)
			return NULL;
	}

	/* A large cell gets an allocation of its own. */
	small = heap_size_class(size, &size_class);
	if (!small) {
		cell = heap_alloc_large(heap, type, size);
		if (cell == NULL)
			return NULL;

		/* Succeeded: the large cell has its type (and its card is dirty when it is old among young cells). */
		cell->type = type;
		heap_card_dirty_new(heap, cell);
		return cell;
	}

	/* A cell that may move is made young, while the heap makes young cells and no pretenure scope runs. */
	if (!heap->young_off && type != NULL && (type->flags & VM_CELL_PRETENURE) == 0U && heap->pretenure == 0U && collects) {
		cell = heap_alloc_young(heap, type, size_class);
		if (cell != NULL)
			return cell;
	}

	/* Takes a new block when the size class has no free cell of the type's kind. */
	eager = type != NULL && type->finalize != NULL && (type->flags & VM_CELL_LAZY_SWEEP) == 0U;
	free_list = &heap->free_lists[eager][size_class];
	while (*free_list == NULL) {
		/* A block the last collection left unswept gives its free cells first. */
		block = NULL;
		if (!eager)
			block = heap->unswept[size_class];
		if (block != NULL) {
			heap_sweep_unswept(heap, block);
			continue;
		}

		/* None is left: a new block. */
		error = heap_add_block(heap, size_class, eager);
		if (error != 0)
			return NULL;
	}

	/* Unlinks the first free cell and marks it in use in its block. */
	cell = *free_list;
	*free_list = *(void **)cell;
	block = heap_block_of(heap, (uintptr_t)cell);
	index = vm_block_cell_index(block, (uint32_t)((unsigned char *)cell - (unsigned char *)block - block->first_offset));
	heap_set_bit(block->allocated, index);
	block->used++;

	/* Clears the cell and gives it its type. */
	memset(cell, 0, heap_class_sizes[size_class]);
	cell->type = type;

	/* A cell made outside the young cells while there are some starts with a dirty card (no barrier follows its first stores). */
	heap_card_dirty_new(heap, cell);

	/* Counts the cell for the collector's thresholds. */
	heap->live_bytes += heap_class_sizes[size_class];
	heap->live_cells++;
	heap->allocated_since += heap_class_sizes[size_class];

	/* Succeeded: the cell lives while something reaches it. */
	return cell;
}

/*
 * Allocates a cell among the old cells, whatever its type: one that is
 * never moved and that a C structure may keep by its address (an atom).
 * Otherwise as vm_heap_alloc.
 */
void *
vm_heap_alloc_old(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	size_t size)
{
	void *cell;

#if VM_GC_TEST_STACK
	/* The test of moving takes the cell for one that is never to move, whatever its type. */
	heap->test_making_fixed++;
#endif

	/* Made as inside a pretenure scope. */
	heap->pretenure++;
	cell = vm_heap_alloc(heap, type, size);
	heap->pretenure--;

#if VM_GC_TEST_STACK
	/* The next cell is what its type says. */
	heap->test_making_fixed--;
#endif
	assert(cell == NULL || !vm_heap_is_young(heap, cell));

	/* The cell, or NULL. */
	return cell;
}

#if VM_GC_TEST_STACK
/*
 * The place where an array of values an object or a table owns is about to
 * grow (VM_HEAP_GROW_POINT), which may collect as an allocation does: in the
 * test of moving the heap collects here when one is due.  held is how many
 * values there is room for now; as many again count as allocated.
 */
void
vm_heap_test_grow(
	struct vm_heap *heap,
	size_t held)
{
	/* A place that may collect, whether the test runs or not. */
	heap_test_point(heap);

	/* Without the test the heap collects at its allocations only. */
	if (!heap->move_stress)
		return;

	/* Collects when enough has been allocated since the last collection, as an allocation does. */
	if (heap->allocated_since >= heap->threshold && heap->lent == 0U)
		vm_heap_collect(heap);

	/* The new array: twice the room there is. */
	heap->allocated_since += (held + 1U) * 2U * sizeof(vm_value);
}
#endif

/*
 * Tells whether a cell is young: in the young pool, whose blocks a minor
 * collection may empty and move its cells out of.  No cell is while the heap
 * has no young cells.
 */
int
vm_heap_is_young(
	const struct vm_heap *heap,
	const void *cell)
{
	/* One compare over the young blocks' range. */
	return (uintptr_t)cell - heap->young_base < heap->young_size;
}

/*
 * Collects the heap: marks everything reachable and frees the rest.
 */
void
vm_heap_collect(
	struct vm_heap *heap)
{
	int64_t started;
	size_t cursor;
	int moving;
	int error;

	/* A collection never nests (a finalizer or tracer cannot start one). */
	if (heap->collecting)
		return;

	/*
	 * Nor does it run while the heap is lent, nor on a thread it is lent to:
	 * the scan would walk this thread's stack and miss the cells the other
	 * thread holds.
	 */
	if (heap->lent != 0U)
		return;
	if (heap_borrower) {
		portable_atomic_fetch_add(&heap_borrower_slips, 1UL, PORTABLE_RELAXED);
		return;
	}

#if VM_GC_TEST_STACK
	/* Nor in a stretch of code that said nothing would. */
	heap_test_point(heap);
#endif

#if HEAP_FAKE_FRAMES
	/* The collector reads the poisoned places. */
	if (heap->move_dead != 0U)
		heap_guard_poison(heap, 0);
#endif

	/*
	 * The young cells are made old first (but for the pinned ones, which stay
	 * young), which checks the barrier too.  While the heap makes none, those
	 * left stay as they are and the cards start anew: the marks below dirty
	 * the card of each old cell that refers to one.
	 */
	if (heap->young_off)
		heap->last_sweep_us = heap->sweep_us;
	heap->sweep_us = 0;
	if (heap->pool_count != 0U && heap->young_off) {
		heap_clean_cards(heap);
	} else if (heap->pool_count != 0U) {
		heap_minor(heap, 1);
	}
	heap->collecting = 1;
	started = wb_stats_now_us();

	/* Without young cells, the check of the write barrier reads the cells the last collection left alive, before their marks are cleared; cells that move keep no address to compare their references by. */
	if (heap->edges != NULL && (heap->pool_count != 0U || heap->move_stress))
		vm_heap_edges_reset(heap->edges);
	if (heap->verify != VM_GC_VERIFY_OFF && heap->pool_count == 0U) {
		if (heap->edges != NULL && !heap->move_stress) {
			heap_verify_edges(heap);
		} else {
			heap_verify(heap);
		}
	}

	/* The cells the last collection left unfinalized go first: a stale mark or a dead cell a stack word points at must not come back. */
	(void)heap_sweep_pending(heap, 0);

	/*
	 * Spills the callee-saved registers into this frame, so a cell held only
	 * in a register is on the stack the scan below walks.
	 */
	PORTABLE_SPILL_REGISTERS();

	/* A collection that moves cells pins what it reaches by value; one without memory for the pins moves nothing, and says so. */
	moving = 0;
	if (heap->move_stress) {
		error = heap_clear_pins(heap);
		if (error == 0) {
			moving = 1;
			heap->head.gc_phase = VM_GC_PHASE_MARK;
		} else {
			fprintf(stderr, "browser: gc move: no memory for the pins, this collection moves nothing\n");
		}
	}

	/* Without young cells, moves and checks a mark has only the old cells' bits to set. */
	heap->mark_plain = !moving && heap->pool_count == 0U && heap->verify == VM_GC_VERIFY_OFF;

	/* Marks from the atoms, the roots, the tracers and the stack, and follows the cells marked. */
	heap_clear_marks(heap);
	cursor = 0;
	(void)heap_mark_atoms(heap, &cursor, 0);
	heap_mark_root_set(heap);
	heap_scan_stack(heap);
	heap_drain(heap);

	/* Marks what the weak cells keep for their marked keys, and drops what the dead keys held. */
	heap_settle_weak(heap);
	heap->mark_plain = 0;

	/* The test of moving: each cell that may move moves, the slots are fixed, and the old places are poisoned. */
	if (moving) {
		heap_move_marked(heap);
		heap->head.gc_phase = VM_GC_PHASE_FIX;
		heap_fix_roots(heap);
		(void)heap_trace_live(heap);
		heap->head.gc_phase = VM_GC_PHASE_NONE;
		heap_poison_moved(heap);
		if (heap->move_dead != 0U)
			heap_poison_dead(heap);
	}

	/* Frees what was not marked, and starts the next cycle of allocations. */
	heap_collect_end(heap, started);

#if HEAP_FAKE_FRAMES
	/* The program is not to touch the poisoned places. */
	if (heap->move_dead != 0U)
		heap_guard_poison(heap, 1);
#endif
}

/*
 * Ends a collection whose marks are complete: sweeps what they left out,
 * sets when the next collection is due, and counts this one, which has held
 * up the program since started (wb_stats_now_us).
 */
void
heap_collect_end(
	struct vm_heap *heap,
	int64_t started)
{
	int64_t elapsed;
	size_t due;

	/* Frees what was not marked. */
	heap_sweep(heap);

	/* The next collection comes when as much was allocated as is live, or when a test asks for it. */
	due = heap_due_bytes(heap);
	if (heap->verify_every != 0U)
		due = heap->verify_every;
	if (heap->move_every != 0U && (heap->verify_every == 0U || heap->move_every < due))
		due = heap->move_every;
	if (heap->stress)
		due = 0;
	heap_collect_at(heap, due);
	heap->allocated_since = 0;
	heap->external_since = 0;
	heap->stack_stale = HEAP_STALE_CALLS;
	heap->collections++;
	heap_young_start(heap);

	/* Counts the collection (one the waiting thread ran apart: it held up nothing), and the live bytes it left against the last ones. */
	elapsed = wb_stats_now_us() - started;
	heap->last_collect_us = elapsed;
	if (heap->idle_collect) {
		wb_stats_add(WB_STAT_JS_GC_IDLE_COUNT, 1);
		wb_stats_add(WB_STAT_JS_GC_IDLE_US, elapsed);
	} else {
		wb_stats_add(WB_STAT_JS_GC_COUNT, 1);
		wb_stats_add(WB_STAT_JS_GC_US, elapsed);
		wb_stats_max(WB_STAT_JS_GC_MAX_US, elapsed);
	}
	wb_stats_add(WB_STAT_JS_LIVE_BYTES, (int64_t)heap->live_bytes - (int64_t)heap->stats_live_bytes);
	heap->stats_live_bytes = heap->live_bytes;

	/* The heap may allocate again. */
	heap->collecting = 0;
}

/*
 * Chooses the least number of bytes a new heap allocates between two
 * collections: the smaller where the machine has at most 2 GiB of physical
 * memory, the larger where it has more or does not tell.
 */
static size_t
heap_choose_least(void)
{
	uint64_t memory;
	int error;

	/* The machine's memory. */
	error = wb_os_physical_memory(&memory);
	if (error == 0 && memory <= HEAP_SMALL_MEMORY)
		return VM_HEAP_LEAST_SMALL;

	/* There is memory to spare. */
	return VM_HEAP_LEAST_LARGE;
}

/*
 * Reports how many bytes may be allocated until the next collection: as many
 * as are live, in the cells and outside, and no fewer than the least.
 *
 * What is outside counts up to HEAP_EXTERNAL_LEASTS times the least, because a
 * collection costs no more for those bytes, and with all of them as much
 * garbage of small cells would gather beside a few large buffers.
 */
static size_t
heap_due_bytes(
	const struct vm_heap *heap)
{
	size_t most;
	size_t due;

	/* The bytes outside, so that a program that keeps ever more buffers does not collect for each few of them. */
	most = HEAP_EXTERNAL_LEASTS * heap->least_bytes;
	due = heap->external_bytes;
	if (due > most)
		due = most;

	/* A collection costs what is live in the cells, so it comes when that much more was made. */
	due += heap->live_bytes;
	if (due < heap->least_bytes)
		due = heap->least_bytes;

	/* The count from one collection to the next. */
	return due;
}

/* Sets how many bytes are allocated from one collection to the next, which the allocations look at as well. */
static void
heap_collect_at(
	struct vm_heap *heap,
	size_t bytes)
{
	/* The next look is at the collection itself. */
	heap->collect_at = bytes;
	heap->threshold = bytes;
}

/* Makes the marks and visits look at every address but NULL. */
static void
heap_reach_all(
	struct vm_heap *heap)
{
	/* From 1 to the last address. */
	heap->head.reach_base = 1U;
	heap->head.reach_size = (uintptr_t)-1;
}

/*
 * Marks a cell reachable, to be traced before the collection ends.  The
 * cell is given by value, so it is pinned: the running collection does not
 * move it (vm_heap_visit is the form that lets it move).
 *
 * Only a trace function or a tracer calls this, during a collection, through
 * vm_heap_mark, which passes over NULL and the cells the collection does not
 * look at.
 */
void
vm_heap_mark_reached(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_block *block;
	uint32_t index;
	int marked;

	/* The common collection: the mark of a cell of an old block, which is traced once. */
	if (heap->mark_plain) {
		block = heap_block_of(heap, (uintptr_t)cell);
		if (block != NULL) {
			index = vm_block_cell_index(block, (uint32_t)((unsigned char *)cell - (unsigned char *)block - block->first_offset));
			marked = heap_bit(block->marked, index);
			if (marked)
				return;
			heap_set_bit(block->marked, index);
			block->live++;
			heap_queue_cell(heap, cell);
			return;
		}
	}

	/* While the slots are fixed, a cell given by value was pinned and stays where it is (one that moved was missed by the marks). */
	if (heap->head.gc_phase == VM_GC_PHASE_FIX) {
		if (heap_fix_cell(heap, cell) != cell)
			heap_report_stale(heap, cell, "a moved cell given by value");
		return;
	}

	/* Marked and pinned, precisely. */
	heap_mark_cell(heap, cell, HEAP_REACH_PIN | HEAP_REACH_PRECISE);
}

/*
 * Marks a cell the running collection reached (reach, HEAP_REACH_*): pinned
 * when it was reached by value or by a stack word, and checked for a cell a
 * collection moved when it was reached precisely.  A cell this heap does not
 * collect marks nothing.
 */
void
heap_mark_cell(
	struct vm_heap *heap,
	struct vm_cell *cell,
	unsigned reach)
{
	struct vm_block *block;
	struct vm_large *large;
	uint32_t index;
	int marked;

	/* The check of the barrier reads slots, some of it here before any mark is looked at. */
	if (heap->verify_owner != NULL) {
		/* Every reference the cell being read holds is kept. */
		if (heap->edges_reading) {
			heap_verify_edges_add(heap, cell);
			return;
		}

		/* With young cells, a slot of a clean old cell that refers to a young cell is a store without its barrier. */
		if (heap->pool_count != 0U) {
			block = heap_pool_of(heap, (uintptr_t)cell);
			if (block != NULL && block->role == VM_ROLE_YOUNG)
				heap_verify_target(heap, cell, 1);
			return;
		}
	}

	/* A minor collection marks only the young cells (an old one is live by its rules). */
	if (heap->minor) {
		block = heap_pool_of(heap, (uintptr_t)cell);
		if (block == NULL)
			return;
		if (block->role == VM_ROLE_FREE) {
			if ((reach & HEAP_REACH_PRECISE) != 0U)
				heap_report_stale(heap, cell, "a reference into a freed young block");
			return;
		}

		/* The cell whose slot this is refers to a young cell, so its card stays dirty and its slots are fixed. */
		heap->young_seen = 1;
		index = vm_block_cell_index(block, (uint32_t)((unsigned char *)cell - (unsigned char *)block - block->first_offset));
		if (!heap_bit(block->allocated, index))
			heap_report_stale(heap, cell, "a reference to a freed young cell");
		if ((reach & HEAP_REACH_PIN) != 0U)
			heap_set_bit(block->pinned, index);
		marked = heap_bit(block->marked, index);
		if (marked)
			return;
		heap_set_bit(block->marked, index);
		block->live++;
		heap->live_by_age[block->ages[index]] += block->cell_size;
		heap_queue_cell(heap, cell);
		return;
	}

	/* Finds the cell's mark and stops when it is already set (a collection that moves cells pins it first). */
	block = heap_block_of(heap, (uintptr_t)cell);
	if (block != NULL) {
		if (block->role != VM_ROLE_OLD && heap->tracing != NULL)
			heap_remember(heap, heap->tracing);
		index = vm_block_cell_index(block, (uint32_t)((unsigned char *)cell - (unsigned char *)block - block->first_offset));
		if ((reach & HEAP_REACH_PIN) != 0U && heap->head.gc_phase == VM_GC_PHASE_MARK)
			heap_set_bit(block->pinned, index);
		marked = heap_bit(block->marked, index);
		if (marked)
			return;

		/* The check of the barrier only reads the slots: a cell the last collection did not leave is new. */
		if (heap->verify_owner != NULL) {
			heap_verify_target(heap, cell, heap_bit(block->allocated, index));
			return;
		}

		/* The old place of a moved cell: a stack word's guess is passed over, a precise reference is a fault. */
		if (cell->type == &heap_moved_type) {
			if ((reach & HEAP_REACH_PRECISE) == 0U)
				return;
			heap_report_stale(heap, cell, "a reference to the old place of a moved cell");
		}

		/* The mark says the cell is reached and queued; it is traced once. */
		heap_set_bit(block->marked, index);
		block->live++;
	} else {
		/* A freed block of the young pool holds no cell: a precise reference into it is stale. */
		if (heap_pool_of(heap, (uintptr_t)cell) != NULL) {
			if ((reach & HEAP_REACH_PRECISE) != 0U)
				heap_report_stale(heap, cell, "a reference into a freed young block");
			return;
		}

		/* Only a registered large allocation is a GC cell; manual realms are external. */
		large = heap_large_of(heap, (uintptr_t)cell);
		if (large == NULL || heap_large_cell(large) != cell)
			return;
		if (large->marked)
			return;

		/* The place of a dead cell, kept out of use by the test of moving. */
		if (cell->type == &heap_moved_type) {
			if ((reach & HEAP_REACH_PRECISE) == 0U)
				return;
			heap_report_stale(heap, cell, "a reference to the old place of a moved cell");
		}

		/* The check of the barrier only reads the slots; a large cell is made old, so it is never a new one. */
		if (heap->verify_owner != NULL)
			return;

		/* The mark says the cell is reached and queued; it is traced once. */
		large->marked = 1;
	}

	/* Its references are followed later. */
	heap_queue_cell(heap, cell);
}

/* Dirties the card of a cell that a major collection found to refer to a young cell, unless it is young too. */
static void
heap_remember(
	struct vm_heap *heap,
	const struct vm_cell *owner)
{
	/* A young owner is traced whole. */
	if (vm_heap_is_young(heap, owner))
		return;

	/* The owner's card. */
	vm_heap_barrier_sized(heap, (struct vm_cell *)owner);
}

/*
 * Takes a cell a slot or a value refers to while the slots are fixed: the
 * new address of a cell the collection moved, or the cell itself.  The old
 * place of a cell moved by an earlier collection is a fault (a slot the
 * earlier one did not fix).
 */
static struct vm_cell *
heap_fix_cell(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_block *block;

	/* A minor collection moved only young cells; a slot that refers to a young cell now keeps its card dirty. */
	if (heap->minor) {
		block = heap_pool_of(heap, (uintptr_t)cell);
		if (block == NULL)
			return cell;
		if (block->role == VM_ROLE_FREE || cell->type == &heap_moved_type)
			heap_report_stale(heap, cell, "a reference to the old place of a moved cell");
		if (heap->verify != VM_GC_VERIFY_OFF || heap->move_stress)
			heap_verify_marked(heap, block, cell);
		if (cell->type == &vm_forwarded_type) {
			cell = ((struct vm_forwarded *)cell)->to;
			block = heap_pool_of(heap, (uintptr_t)cell);
		}
		if (block != NULL && block->role == VM_ROLE_TO)
			heap->young_seen = 1;
		return cell;
	}

	/* Only a cell of a block can have moved (a large cell, a realm outside the heap never does); a freed young block holds none. */
	if (heap_block_of(heap, (uintptr_t)cell) == NULL) {
		if (heap_pool_of(heap, (uintptr_t)cell) != NULL)
			heap_report_stale(heap, cell, "a reference into a freed young block");
		return cell;
	}

	/* A moved cell's new place. */
	if (cell->type == &vm_forwarded_type)
		return ((struct vm_forwarded *)cell)->to;

	/* A slot left pointing at the poisoned old place of a cell moved before. */
	if (cell->type == &heap_moved_type) {
		heap_report_stale(heap, cell, "a reference to the old place of a moved cell");
	}

	/* A cell that stayed. */
	return cell;
}

/*
 * Visits a cell slot while a collection may move cells (vm_heap_visit):
 * marks the cell without pinning it, or writes its new address into the
 * slot once it moved.
 */
void
vm_heap_visit_cell(
	struct vm_heap *heap,
	struct vm_cell **slot)
{
	struct vm_cell *cell;

	/* An empty slot refers to nothing. */
	cell = *slot;
	if (cell == NULL)
		return;

	/* Marking: the cell may move. */
	if (heap->head.gc_phase == VM_GC_PHASE_MARK) {
		heap_mark_cell(heap, cell, HEAP_REACH_PRECISE);
		return;
	}

	/* Fixing: the new address, when it moved. */
	cell = heap_fix_cell(heap, cell);
	if (cell != *slot)
		*slot = cell;
}

/* Visits a value slot that refers to a cell while a collection may move cells (vm_heap_visit_value). */
void
vm_heap_visit_slot_value(
	struct vm_heap *heap,
	vm_value *slot)
{
	struct vm_cell *cell;
	struct vm_cell *fixed;

	/* Marking: the cell may move. */
	cell = vm_value_as_cell(*slot);
	if (heap->head.gc_phase == VM_GC_PHASE_MARK) {
		heap_mark_cell(heap, cell, HEAP_REACH_PRECISE);
		return;
	}

	/* Fixing: the new address, when it moved. */
	fixed = heap_fix_cell(heap, cell);
	if (fixed != cell)
		*slot = vm_value_cell(fixed);
}

/*
 * Marks the cell a word points into, if it points into a live cell, and
 * pins it.
 *
 * The stack scan uses this, and so can a subsystem that holds cells in
 * words it cannot tell from numbers.
 */
void
vm_heap_mark_word(
	struct vm_heap *heap,
	uintptr_t word)
{
	struct vm_block *block;
	struct vm_cell *cell;

	/* While the slots are fixed, the cell a word pinned stayed where it is; one left young keeps the card of the cell that holds the word dirty. */
	if (heap->head.gc_phase == VM_GC_PHASE_FIX) {
		if (!heap->minor)
			return;
		block = heap_pool_of(heap, word);
		if (block != NULL && block->role == VM_ROLE_TO)
			heap->young_seen = 1;
		return;
	}

	/* A minor collection looks only at the young pool. */
	if (heap->minor && word - heap->young_base >= heap->young_size)
		return;

	/* Finds the cell, if any, and marks and pins it (the word may be a stale guess). */
	cell = vm_heap_find_cell(heap, word);
	if (cell != NULL)
		heap_mark_cell(heap, cell, HEAP_REACH_PIN);
}

/*
 * Visits a word kept where the collector may write: a value, or a raw
 * number that never equals the address of a cell's start.  A word equal to
 * a cell's start refers to that cell, which may move (the word is then
 * rewritten); one that points inside a cell pins it.
 *
 * The frames of a realm's stack use this for the words of code whose
 * registers hold only values.
 */
void
vm_heap_visit_word(
	struct vm_heap *heap,
	vm_value *slot)
{
	struct vm_cell *cell;
	uintptr_t word;

	/* A word wider than an address (a number's bits on a 32-bit machine) points nowhere. */
	word = (uintptr_t)*slot;
	if ((vm_value)word != *slot)
		return;

	/* Finds the cell, if any. */
	cell = vm_heap_find_cell(heap, word);
	if (cell == NULL)
		return;

	/* A collection that moves nothing marks it. */
	if (heap->head.gc_phase == VM_GC_PHASE_NONE) {
		vm_heap_mark(heap, cell);
		return;
	}

	/* Marking: a word at the cell's start refers to it and lets it move; one inside it pins it. */
	if (heap->head.gc_phase == VM_GC_PHASE_MARK) {
		if ((uintptr_t)cell == word) {
			heap_mark_cell(heap, cell, HEAP_REACH_PRECISE);
		} else {
			heap_mark_cell(heap, cell, HEAP_REACH_PIN | HEAP_REACH_PRECISE);
		}
		return;
	}

	/* Fixing: the new address of a cell that moved (only one referred to at its start can have). */
	if ((uintptr_t)cell == word && cell->type == &vm_forwarded_type) {
		cell = ((struct vm_forwarded *)cell)->to;
		*slot = vm_value_cell(cell);
	}
	if (heap->minor && heap_pool_of(heap, (uintptr_t)cell) != NULL && heap_pool_of(heap, (uintptr_t)cell)->role == VM_ROLE_TO)
		heap->young_seen = 1;
}

/*
 * Hands the heap a cell whose references are weak, reached in the running
 * collection.
 *
 * The cell's type has its visit and clear run once the strong marks are
 * done.  Only a trace function calls this, during a collection.
 */
void
vm_heap_add_weak(
	struct vm_heap *heap,
	struct vm_cell *cell,
	const struct vm_weak_type *type)
{
	struct vm_weak_entry entry;
	int error;

	/* The check of the barrier reads every key and value at once (vm_heap_mark_ephemeron). */
	if (heap->verify_owner != NULL) {
		type->visit(heap, cell);
		return;
	}

	/* While the slots are fixed, the cell's keys and values are found at their new places. */
	if (heap->head.gc_phase == VM_GC_PHASE_FIX) {
		type->update(heap, cell);
		return;
	}

	/* Its keys and values may be young without a mark here, so its card is traced again to fix them. */
	heap->young_seen = 1;
	if (!heap->minor && heap->pool_count != 0U)
		heap_remember(heap, cell);

	/* In a walk that stands for the list, the cell's turn is now. */
	if (heap->weak_walk != HEAP_WEAK_LIST) {
		if (heap->weak_walk == HEAP_WEAK_VISIT) {
			type->visit(heap, cell);
		} else {
			type->clear(heap, cell);
		}
		return;
	}

	/* Keeps the cell for the rounds after the drain; once one is refused memory, walks find all of them (heap_settle_weak). */
	if (heap->weak_lost)
		return;
	entry.cell = cell;
	entry.type = type;
	error = wb_vector_push(&heap->weak, &entry);
	if (error != 0)
		heap->weak_lost = 1;
}

/*
 * Tells whether the running collection has marked a cell.
 *
 * A cell this heap does not collect (none of its blocks or large cells)
 * counts as marked, so it is never taken for dead.
 */
int
vm_heap_is_marked(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_block *block;
	struct vm_large *large;
	uint32_t index;
	int marked;

	/* In a minor collection every old cell counts as marked. */
	if (heap->minor) {
		block = heap_pool_of(heap, (uintptr_t)cell);
		if (block == NULL || block->role == VM_ROLE_FREE)
			return 1;
		index = vm_block_cell_index(block, (uint32_t)((unsigned char *)cell - (unsigned char *)block - block->first_offset));
		marked = heap_bit(block->marked, index);
		return marked;
	}

	/* A small cell's mark. */
	block = heap_block_of(heap, (uintptr_t)cell);
	if (block != NULL) {
		index = vm_block_cell_index(block, (uint32_t)((unsigned char *)cell - (unsigned char *)block - block->first_offset));
		marked = heap_bit(block->marked, index);
		return marked;
	}

	/* Anything that is not a registered large cell is not the collector's. */
	large = heap_large_of(heap, (uintptr_t)cell);
	if (large == NULL || heap_large_cell(large) != cell)
		return 1;

	/* A large cell's mark. */
	marked = large->marked != 0;
	return marked;
}

/*
 * Marks an ephemeron's value when its key is marked.
 *
 * While the heap indexes the ephemerons, an unmarked key's entry is kept
 * until the key is reached, so that the value is marked then.  Only a weak
 * type's visit calls this, during a collection.
 */
void
vm_heap_mark_ephemeron(
	struct vm_heap *heap,
	struct vm_cell *key,
	vm_value value)
{
	struct vm_ephemeron *entry;
	size_t bucket;
	int marked;
	int is_cell;
	int grown;

	/* The check of the barrier reads the key and the value as slots of the table. */
	if (heap->verify_owner != NULL) {
		vm_heap_mark(heap, key);
		vm_heap_mark_value(heap, value);
		return;
	}

	/* A marked key keeps its value (which may move: the weak type's update fixes its slot). */
	marked = vm_heap_is_marked(heap, key);
	if (marked) {
		if (vm_value_is_cell(value))
			heap_mark_cell(heap, vm_value_as_cell(value), HEAP_REACH_PRECISE);
		return;
	}

	/* Without an index the key's turn comes in a later round; a value that is no cell holds nothing to mark. */
	if (!heap->ephemeron_indexing)
		return;
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return;

	/* Makes room for the entry; without room the rounds go on without the index. */
	if (heap->ephemeron_count == heap->ephemeron_capacity) {
		grown = heap_ephemeron_grow(heap);
		if (!grown) {
			heap->ephemeron_indexing = 0;
			return;
		}
	}

	/* Waits for the key: the entry joins its chain, and fires when the key is traced. */
	entry = &heap->ephemerons[heap->ephemeron_count];
	bucket = heap_ephemeron_bucket(heap, key);
	entry->key = key;
	entry->value = value;
	entry->next = heap->ephemeron_heads[bucket];
	heap->ephemeron_heads[bucket] = (uint32_t)heap->ephemeron_count;
	heap->ephemeron_count++;
}

/*
 * Registers a slot whose cell every collection keeps alive.
 *
 * The slot is read at each collection, so it may change between them.
 */
int
vm_heap_add_root(
	struct vm_heap *heap,
	struct vm_cell **slot)
{
	int error;

	/* Adds the slot to the list. */
	error = wb_vector_push(&heap->roots, &slot);
	if (error != 0)
		return error;

	/* Succeeded: the slot is a root until removed. */
	return 0;
}

/*
 * Finds the code kept under a key, or NULL when none is.
 */
struct vm_code *
vm_heap_kept_code(
	struct vm_heap *heap,
	const void *key)
{
	unsigned index;

	for (index = 0; index < VM_KEPT_CODE_MAX; index++) {
		if (heap->kept_codes[index] != NULL && heap->kept_keys[index] == key)
			return heap->kept_codes[index];
	}
	return NULL;
}

/*
 * Keeps compiled code under a key, alive as long as the heap.
 *
 * A full table keeps nothing; the caller still has the code to run.
 */
void
vm_heap_keep_code(
	struct vm_heap *heap,
	const void *key,
	struct vm_code *code)
{
	unsigned index;

	for (index = 0; index < VM_KEPT_CODE_MAX; index++) {
		if (heap->kept_codes[index] == NULL) {
			heap->kept_keys[index] = key;
			heap->kept_codes[index] = code;
			return;
		}
	}
}

/*
 * Stops treating a slot as a root.
 */
void
vm_heap_remove_root(
	struct vm_heap *heap,
	struct vm_cell **slot)
{
	struct vm_cell ***slots;
	size_t index;

	/*
	 * Finds the slot and moves the last one into its place.  The search
	 * starts from the last slot added: a native function's roots are
	 * removed in the reverse order they were added, after the page's
	 * long-lived ones.
	 */
	slots = heap->roots.items;
	for (index = heap->roots.count; index > 0; index--) {
		/* Keeps looking past other slots. */
		if (slots[index - 1U] != slot)
			continue;

		/* Closes the gap with the last slot. */
		slots[index - 1U] = slots[heap->roots.count - 1U];
		wb_vector_pop(&heap->roots);
		return;
	}
}

/*
 * Registers a function that marks the cells a subsystem holds outside the
 * heap; it is called with context at every collection.
 */
int
vm_heap_add_tracer(
	struct vm_heap *heap,
	vm_tracer tracer,
	void *context)
{
	struct vm_tracer_entry entry;
	int error;

	/* Adds the tracer to the list. */
	entry.tracer = tracer;
	entry.context = context;
	error = wb_vector_push(&heap->tracers, &entry);
	if (error != 0)
		return error;

	/* Succeeded: the tracer runs until removed. */
	return 0;
}

/*
 * Removes a tracer registered with the same function and context.
 */
void
vm_heap_remove_tracer(
	struct vm_heap *heap,
	vm_tracer tracer,
	void *context)
{
	struct vm_tracer_entry *entries;
	size_t last;
	size_t index;

	/*
	 * Finds the tracer and moves the last one into its place.  The search
	 * starts from the last tracer added: a native operation removes its
	 * tracers in the reverse order it added them, after the long-lived
	 * ones the realms and the page registered, so the usual removal is a
	 * pop of the last entry.
	 */
	entries = heap->tracers.items;
	last = heap->tracers.count;
	for (index = last; index > 0; index--) {
		/* Keeps looking past other tracers. */
		if (entries[index - 1U].tracer != tracer || entries[index - 1U].context != context)
			continue;

		/* Closes the gap with the last tracer. */
		entries[index - 1U] = entries[last - 1U];
		wb_vector_pop(&heap->tracers);
		return;
	}
}

/*
 * Finds the live cell a word points into (its start or any byte inside).
 *
 * Returns NULL when the word points at no cell in use, or at a dead cell
 * that the last collection left for a later sweep.
 */
struct vm_cell *
vm_heap_find_cell(
	struct vm_heap *heap,
	uintptr_t word)
{
	struct vm_block *block;
	struct vm_large *large;
	uintptr_t offset;
	uint32_t index;
	int in_use;

	/* A word outside every cell's range is rejected at once. */
	if (word < heap->lowest || word >= heap->highest)
		return NULL;

	/* A word inside a block names the cell at its offset, if that cell is in use. */
	block = heap_block_of(heap, word);
	if (block != NULL) {
		offset = word - (uintptr_t)block;
		if (offset < block->first_offset)
			return NULL;

		/* The cell at that offset must exist and be in use. */
		index = vm_block_cell_index(block, (uint32_t)(offset - block->first_offset));
		if (index >= block->cell_count)
			return NULL;
		in_use = heap_bit(block->allocated, index);
		if (!in_use)
			return NULL;

		/* A block the last collection left unswept still holds its dead cells: only the marked ones live. */
		if (block->state == VM_BLOCK_UNSWEPT && !heap_bit(block->marked, index))
			return NULL;

		/* Succeeded: the word is inside this small cell. */
		return (struct vm_cell *)heap_block_cell(block, index);
	}

	/* Otherwise the word may point into a large cell. */
	large = heap_large_of(heap, word);
	if (large == NULL)
		return NULL;

	/* Succeeded: the word is inside a large cell. */
	return heap_large_cell(large);
}

/*
 * Tells the heap that its cells own bytes more outside it (an ArrayBuffer's),
 * or, with a negative count, that they own so many fewer.
 *
 * What is added counts as allocated since the last collection, all of it (the
 * bound of heap_due_bytes is not for this side: with it large owners that
 * die would not bring a collection); what goes counts no longer, for it is
 * freed without a collection, but takes no more away than was added here
 * since then: the cells made since are still to be collected.  It never
 * collects here: the next allocation of a cell does, when one is due.  The
 * heap's limit does not include it.  Only the heap's thread calls this, in a
 * finalizer too.
 *
 * A type whose finalizer calls this is not VM_CELL_LAZY_SWEEP: owners that
 * the last collection found dead would be subtracted from what came after
 * it, and the next collection would be late.
 */
void
vm_heap_external(
	struct vm_heap *heap,
	ptrdiff_t bytes)
{
	size_t gone;

	/* More bytes, which bring the next collection nearer. */
	if (bytes >= 0) {
		/* What the functions that made such an owner leave on the C stack is worth clearing. */
		if ((size_t)bytes >= HEAP_STALE_BYTES)
			heap->stack_stale = HEAP_STALE_CALLS;
		heap->external_bytes += (size_t)bytes;
		heap->external_since += (size_t)bytes;
		heap->allocated_since += (size_t)bytes;
		return;
	}

	/* Fewer bytes than were told of before. */
	gone = (size_t)0 - (size_t)bytes;
	assert(gone <= heap->external_bytes);
	heap->external_bytes -= gone;

	/* The count since the last collection loses what was added to it here, and nothing for the bytes that are older. */
	if (gone > heap->external_since)
		gone = heap->external_since;
	heap->external_since -= gone;
	heap->allocated_since -= gone;
}

/*
 * Takes memory of the C library's allocator that its object gives up before
 * it dies, to free it at the end of the round (vm_pin_round_end).
 *
 * It is not freed at once because a native function may have taken its
 * address before it ran the script that gave it up, and may still read or
 * write there.  bytes is its size.  Only the heap's thread calls this, and
 * only where script may run: not in a collection, nor on a thread the heap
 * is lent to.
 *
 * Returns 0, or ENOMEM when no more can wait: the memory stays the caller's.
 */
int
vm_heap_free_later(
	struct vm_heap *heap,
	void *memory,
	size_t bytes)
{
	int error;

	assert(!heap->collecting && !heap_borrower);

	/* What waits is bounded, for the round of a script that runs for long does not end. */
	if (bytes > HEAP_LATER_MAX - heap->later_bytes)
		return ENOMEM;

	/* Adds the memory to what waits. */
	error = wb_vector_push(&heap->later, &memory);
	if (error != 0)
		return error;
	heap->later_bytes += bytes;

	/* Succeeded: the heap owns the memory. */
	return 0;
}

/*
 * Frees the memory that waits for the end of the round, which no running
 * function has the address of any more.
 */
void
heap_later_free(
	struct vm_heap *heap)
{
	void **memory;
	size_t index;

	/* Each piece of memory was given up once. */
	memory = heap->later.items;
	for (index = 0; index < heap->later.count; index++)
		free(memory[index]);

	/* Nothing waits. */
	wb_vector_clear(&heap->later);
	heap->later_bytes = 0;
}

/*
 * Sets the least number of bytes a heap allocates between two collections,
 * for a heap whose garbage is to stay smaller than the machine's memory asks
 * for (one of many).
 *
 * It is for a new heap.  In one that is in use a larger number counts from
 * the next collection on, and a smaller one brings that collection nearer by
 * what the heap holds now, its garbage as well.
 */
void
vm_heap_set_least(
	struct vm_heap *heap,
	size_t bytes)
{
	size_t due;

	/* The next collection comes sooner, and never later: a test may have set it nearer than the least. */
	heap->least_bytes = bytes;
	due = heap_due_bytes(heap);
	if (heap->collect_at > due)
		heap_collect_at(heap, due);
}

/*
 * Sets what lets go of the cells the embedder keeps alive of its own (NULL:
 * nothing) when an allocation would pass the limit after a collection; the
 * heap collects again after it.  It runs inside the allocation and must not
 * allocate from the heap or run script.
 */
void
vm_heap_set_pressure(
	struct vm_heap *heap,
	vm_pressure pressure,
	void *context)
{
	heap->pressure = pressure;
	heap->pressure_context = context;
}

void
vm_heap_set_reactions(struct vm_heap *heap, vm_reactions reactions, void *context)
{
	heap->reactions = reactions;
	heap->reactions_context = context;
}

void
vm_heap_reactions_queued(struct vm_heap *heap)
{
	heap->reactions_queued++;
}

int
vm_heap_in_native(const struct vm_heap *heap)
{
	return heap->native_depth != 0;
}

/*
 * Makes every allocation collect first (on), or goes back to the usual
 * thresholds (off); a test uses it to meet the collector at every point.
 */
void
vm_heap_set_stress(
	struct vm_heap *heap,
	int on)
{
	size_t due;

	/* The threshold of zero makes the next allocation collect, and each collection keeps it there. */
	heap->stress = on != 0;
	if (heap->stress) {
		heap_collect_at(heap, 0);
		return;
	}

	/* Back to the usual threshold. */
	due = heap_due_bytes(heap);
	heap_collect_at(heap, due);
}

/*
 * Reports the heap's counts.
 */
void
vm_heap_stats(
	const struct vm_heap *heap,
	struct vm_heap_stats *stats)
{
	/* Copies the counts the heap keeps. */
	stats->live_bytes = heap->live_bytes;
	stats->live_cells = heap->live_cells;
	stats->heap_bytes = heap->block_count * (size_t)VM_BLOCK_SIZE;
	stats->collections = heap->collections;
	stats->freed_cells = heap->freed_cells;
	stats->large_cells = heap->large_count;
}

/*
 * Tells whether size bytes more would fit under the heap's limit (always,
 * without one).  When collect is set and they would not, the heap collects
 * first, unless it is lent or collecting, and is asked again.
 */
int
vm_heap_has_room(
	struct vm_heap *heap,
	size_t size,
	int collect)
{
	/* No limit, or room left as the counts stand. */
	if (heap->limit == 0 || (heap->live_bytes <= heap->limit && size <= heap->limit - heap->live_bytes))
		return 1;
	if (!collect || heap->lent != 0U || heap->collecting)
		return 0;

	/* The garbage since the last collection does not count. */
	vm_heap_collect(heap);
	return heap->live_bytes <= heap->limit && size <= heap->limit - heap->live_bytes;
}

/*
 * The write barrier's call (vm.h), for an owner that is not young and may now
 * refer to a young cell: dirties the card the owner starts in and the block's
 * summary, or goes to vm_heap_barrier_sized for a type whose cells may be
 * large (and for every owner while the barrier is checked).
 */
void
vm_heap_barrier_card(
	struct vm_heap *heap,
	struct vm_cell *owner)
{
	struct vm_block *block;

	/* A type whose cells may be large keeps the card in the large cell's header. */
	if (((owner->type->flags | heap->head.slow_flags) & VM_CELL_SIZED) != 0U) {
		vm_heap_barrier_sized(heap, owner);
		return;
	}

	/* The card the owner starts in, and the block's summary. */
	block = (struct vm_block *)((uintptr_t)owner & ~(uintptr_t)VM_HEAP_BLOCK_MASK);
	block->cards[((uintptr_t)owner & VM_HEAP_BLOCK_MASK) >> VM_HEAP_CARD_SHIFT] = VM_HEAP_CARD_DIRTY;
	if (block->clean)
		heap_dirty_block(heap, block);
}

/* Chains an old block that got its first dirty card. */
static void
heap_dirty_block(
	struct vm_heap *heap,
	struct vm_block *block)
{
	/* Before the others. */
	block->clean = 0U;
	block->dirty_next = heap->dirty_blocks;
	heap->dirty_blocks = block;
}

/* Dirties a large cell's card, and chains the cell. */
static void
heap_dirty_large(
	struct vm_heap *heap,
	struct vm_large *large)
{
	/* It is chained already. */
	if (large->card == VM_HEAP_CARD_DIRTY)
		return;

	/* Before the others. */
	large->card = VM_HEAP_CARD_DIRTY;
	large->dirty_next = heap->dirty_large;
	heap->dirty_large = large;
}

/*
 * The write barrier's slow path for the sized types (vm_heap_barrier_card): dirties the card of
 * an owner whose type may have large cells, which is the large cell's own
 * card when the owner is one and its block's card otherwise.  While the
 * barrier is checked every owner comes here, and one that is not a cell of
 * the heap (its start) is reported and aborts; an owner the last collection
 * did not leave (not marked) is new, as a young owner would be, and its card
 * is left as it is so that it hides no store into an old cell beside it.
 */
void
vm_heap_barrier_sized(
	struct vm_heap *heap,
	struct vm_cell *owner)
{
	struct vm_block *block;
	struct vm_large *large;
	uintptr_t offset;
	uint32_t index;
	int in_use;

	/* A cell of a block: its block's card, once it is known to be a cell's start. */
	block = heap_block_of(heap, (uintptr_t)owner);
	if (block != NULL) {
		offset = (uintptr_t)owner - (uintptr_t)block;
		if (heap->head.slow_flags != 0U) {
			index = 0;
			in_use = 0;
			if (offset >= block->first_offset) {
				index = vm_block_cell_index(block, (uint32_t)(offset - block->first_offset));
				if (index < block->cell_count)
					in_use = heap_bit(block->allocated, index);
			}
			if (!in_use || (struct vm_cell *)heap_block_cell(block, index) != owner) {
				fprintf(stderr, "browser: gc verify: the barrier's owner %p is no cell of the heap\n", (void *)owner);
				abort();
			}
			if (!heap->collecting && !heap_bit(block->marked, index) && heap->pool_count == 0U)
				return;
		}
		block->cards[offset >> VM_HEAP_CARD_SHIFT] = VM_HEAP_CARD_DIRTY;
		if (block->clean)
			heap_dirty_block(heap, block);
		return;
	}

	/* A large cell: its own card. */
	large = heap_large_of(heap, (uintptr_t)owner);
	if (large != NULL && heap_large_cell(large) == owner) {
		if (heap->head.slow_flags != 0U && !heap->collecting && !large->marked && heap->pool_count == 0U)
			return;
		heap_dirty_large(heap, large);
		return;
	}

	/* Anything else is no cell of the heap, which only the check reports. */
	if (heap->head.slow_flags != 0U) {
		fprintf(stderr, "browser: gc verify: the barrier's owner %p is no cell of the heap\n", (void *)owner);
		abort();
	}
}

/*
 * Has every collection of the young cells trace a cell whole, so that the
 * stores into it need no barrier (a realm, a document: few cells written
 * often).  Reports ENOMEM when the list cannot grow.
 */
int
vm_heap_scan_always(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	int error;

	/* Adds the cell to the list. */
	error = wb_vector_push(&heap->always, &cell);
	if (error != 0)
		return error;

	/* Succeeded: the cell is traced whole until removed. */
	return 0;
}

/* Stops tracing a cell whole (before it is freed); a cell not in the list is nothing to remove. */
void
vm_heap_scan_always_remove(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_cell **cells;
	size_t index;

	/* Finds the cell and moves the last one into its place. */
	cells = heap->always.items;
	for (index = 0; index < heap->always.count; index++) {
		/* Keeps looking past other cells. */
		if (cells[index] != cell)
			continue;

		/* Closes the gap with the last cell. */
		cells[index] = cells[heap->always.count - 1U];
		wb_vector_pop(&heap->always);
		return;
	}
}

/*
 * Begins or ends the check of the write barrier (mode VM_GC_VERIFY_*).
 *
 * While it runs, the barrier takes every value that may be a cell as young
 * and every owner as old, so that each store it is told of dirties the
 * owner's card.  Each collection then first reads the slots of every cell
 * the last collection left alive: a slot that refers to a cell made since
 * then, in a cell whose card is clean (and that is not traced whole), is a
 * store without its barrier, which is named and aborts (or, in the
 * reporting mode, is named once for its pair of types and counted).  The
 * cards are trusted from the first collection after the check began.
 * every asks for a collection each time so many bytes were allocated (0:
 * the usual threshold).
 */
void
vm_heap_set_verify(
	struct vm_heap *heap,
	int mode,
	size_t every)
{
	/* The end: the barrier's ranges are what they are without the check (empty with no young cells), and the threshold the usual one. */
	if (mode == VM_GC_VERIFY_OFF) {
		memset(&heap->head, 0, sizeof(heap->head));
		heap_reach_all(heap);
		if (heap->pool_count != 0U)
			heap_barrier_range(heap);
		heap->verify = VM_GC_VERIFY_OFF;
		heap->verify_armed = 0;
		heap->verify_every = 0;
		vm_heap_edges_destroy(heap->edges);
		heap->edges = NULL;
		return;
	}

	/* Without young cells, every pointer may be young (numbers and the small constants are not), no owner is; with them, the pool's ranges stay.  Every owner is looked at. */
	if (heap->pool_count == 0U) {
		heap->head.target_base = VM_CELL_ALIGN;
		heap->head.target_size = (uintptr_t)(VM_VALUE_DOUBLE_OFFSET - VM_CELL_ALIGN);
		heap->head.owner_base = 0;
		heap->head.owner_size = 0;
	}
	heap->head.slow_flags = VM_CELL_SIZED;

	/* The check, trusted from the next collection, which may come early. */
	heap->verify = mode;
	heap->verify_armed = 0;
	heap->verify_every = every;
	if (every != 0U && heap->collect_at > every)
		heap_collect_at(heap, every);
}

/*
 * Has the check of the write barrier look at every reference a cell gained,
 * until the check ends.
 *
 * The check alone asks for a barrier only where a cell came to refer to one
 * made since the last collection.  A marking that ran between the program's
 * stores would need more: to be told of every reference stored in a cell it
 * has traced.  With this, each collection keeps what every cell refers to,
 * and a cell the last collection left alive that refers to one it did not
 * refer to then, while its card is clean, is a store without its barrier
 * (atoms, and the shape a cell that is no shape points at, need none).
 *
 * It does not see the stores between a cell's allocation and the next
 * collection, nor a cell whose card a store into a neighbour dirtied (a
 * card covers the cells of 512 bytes), and it names at most HEAP_GAINED_MAX
 * of the references one cell gained.  It runs only while the heap has no
 * young cells and moves none.
 *
 * Reports ENOMEM without memory.  The check must be on (vm_heap_set_verify).
 */
int
vm_heap_set_verify_edges(
	struct vm_heap *heap)
{
	struct vm_heap_edges *edges;

	/* Once is enough. */
	assert(heap->verify != VM_GC_VERIFY_OFF);
	if (heap->edges != NULL)
		return 0;

	/* The record of the references, empty: the next collection fills it. */
	edges = vm_heap_edges_create();
	if (edges == NULL)
		return ENOMEM;

	/* Succeeded: the heap keeps the record. */
	heap->edges = edges;
	return 0;
}

/* Reports how many stores without their barrier the check found. */
size_t
vm_heap_verify_violations(
	const struct vm_heap *heap)
{
	/* The count. */
	return heap->verify_violations;
}

/*
 * Begins or ends the test of moving: while it is on, every collection moves
 * each cell it reached only through visited slots (and that may move: not
 * of a type made old, not an atom, not large) to another free cell of its
 * size, fixes every slot, and poisons the old place, which it keeps out of
 * use until the next collection; a precise reference that reaches a
 * poisoned place then aborts.  every asks for a collection each time so
 * many bytes were allocated (0: the usual threshold).
 */
void
vm_heap_set_move_stress(
	struct vm_heap *heap,
	int on,
	size_t every)
{
	/* The switch, and the collections it asks for. */
	heap->move_stress = on != 0;
	heap->move_every = 0;
	if (!heap->move_stress)
		return;
	heap->move_every = every;
	if (every != 0U && heap->collect_at > every)
		heap_collect_at(heap, every);
}

/* Reports how many cells the test of moving moved. */
size_t
vm_heap_moved_cells(
	const struct vm_heap *heap)
{
	/* The count. */
	return heap->moved_cells;
}

/*
 * Begins a scope in which every cell is made among the old cells, never
 * young (the global object and the intrinsics of a realm, which C
 * structures keep by their addresses); scopes nest.
 */
void
vm_heap_pretenure_begin(
	struct vm_heap *heap)
{
	/* One deeper. */
	heap->pretenure++;
}

/* Ends a scope vm_heap_pretenure_begin began. */
void
vm_heap_pretenure_end(
	struct vm_heap *heap)
{
	/* One shallower. */
	assert(heap->pretenure > 0U);
	heap->pretenure--;
}

/*
 * Sets the lender an agent's heaps are lent through (NULL: the work runs on
 * the calling thread), before the agent's first task.
 */
void
vm_agent_set_lender(
	struct vm_agent *agent,
	vm_lender lend,
	void *context)
{
	/* The lender and what it gets back. */
	agent->lend = lend;
	agent->lend_context = context;
}

/*
 * Runs a piece of work that runs no script with the heap lent to the
 * agent's lender, which runs it on its own thread while this one waits; the
 * heap does not collect meanwhile.  Without a lender, or on a thread the
 * heap is lent to already, the work runs here.  Reports the work's outcome.
 */
int
vm_heap_lend(
	struct vm_heap *heap,
	vm_lend_work work,
	void *argument)
{
	struct vm_agent *agent;
	int error;

	/* No lender, or lent already: the work is this thread's. */
	agent = heap->agent;
	if (agent->lend == NULL || heap_borrower) {
		error = work(argument);
		if (error != 0)
			return error;
		return 0;
	}

	/* Lent: no collection until the work came back. */
	heap->lent++;
	error = agent->lend(agent->lend_context, work, argument);
	heap->lent--;
	if (error != 0)
		return error;

	/* Succeeded: the work ran. */
	return 0;
}

/* Tells whether the heap is lent to another thread now (the lending thread's question). */
int
vm_heap_lent(
	const struct vm_heap *heap)
{
	/* Not lent. */
	if (heap->lent == 0U)
		return 0;

	/* Lent. */
	return 1;
}

/*
 * Marks the calling thread as one heaps are lent to (nonzero) or not: it
 * never collects and its vm_heap_lend runs the work at once.
 */
void
vm_thread_set_borrower(
	int borrower)
{
	/* The thread's mark, 0 or 1. */
	heap_borrower = 0;
	if (borrower)
		heap_borrower = 1;
}

/* Tells whether the calling thread is one heaps are lent to. */
int
vm_thread_is_borrower(void)
{
	/* The thread's mark. */
	return heap_borrower;
}

/* Counts a script entered on a borrower thread (a work lent must run none). */
void
vm_borrower_entry(void)
{
	/* Only a borrower's entry counts. */
	if (heap_borrower)
		portable_atomic_fetch_add(&heap_borrower_slips, 1UL, PORTABLE_RELAXED);
}

/*
 * Reports how many times, in the process, a borrower thread entered a
 * script or would have collected (neither should ever happen).
 */
unsigned long
vm_borrower_slips(void)
{
	/* The count. */
	return portable_atomic_load(&heap_borrower_slips, PORTABLE_RELAXED);
}

/*
 * Makes an agent with no task, no request and no deadline.
 */
void
vm_agent_init(
	struct vm_agent *agent)
{
	/* Nothing runs, nothing is asked. */
	memset(agent, 0, sizeof(*agent));
}

/*
 * Begins a task of the agent's thread: gives it the process's next number
 * (never 0 nor VM_AGENT_DEADLINE, and no other agent's task has it) and
 * forgets any request to end an earlier task.
 * Returns the number, which vm_agent_task_current reports to the other
 * threads until vm_agent_task_end.
 */
uint32_t
vm_agent_task_begin(
	struct vm_agent *agent)
{
	uint64_t since;
	uint32_t task;

	/* The process's next number; 0 means no task and the deadline's mark is no task's, so the count skips them when it wraps. */
	do {
		task = portable_atomic_add_fetch(&heap_task_last, 1U, PORTABLE_RELAXED);
	} while (task == 0U || task == VM_AGENT_DEADLINE);
	agent->deadline_ns = 0;

	/* When it began, with its number, for the threads that ask how long it runs (vm_agent_task_since). */
	since = ((uint64_t)(uint32_t)(wb_os_monotonic_ns() / 1000000U) << 32) | (uint64_t)task;
	portable_atomic_store(&agent->since, since, PORTABLE_RELEASE);

	/*
	 * The old request goes before the new number is seen: a thread that
	 * reads the new number (acquire) and asks for it stores after this
	 * clearing, so its request stays.
	 */
	portable_atomic_store(&agent->terminate, 0U, PORTABLE_RELAXED);
	portable_atomic_store(&agent->task, task, PORTABLE_RELEASE);

	/* Succeeded: the task runs under its number. */
	return task;
}

/*
 * Ends the agent's thread's task: no task runs until the next
 * vm_agent_task_begin, and a request to end it or its deadline is put
 * back to none.
 */
void
vm_agent_task_end(
	struct vm_agent *agent)
{
	/* No task runs, and nothing is asked of one (a late request names a task that is gone). */
	portable_atomic_store(&agent->since, 0U, PORTABLE_RELEASE);
	portable_atomic_store(&agent->task, 0U, PORTABLE_RELEASE);
	portable_atomic_store(&agent->terminate, 0U, PORTABLE_RELAXED);
	agent->deadline_ns = 0;
}

/*
 * Reports the number of the task the agent's thread runs, 0 between
 * tasks.  Any thread may call it; the number is what
 * vm_agent_request_termination takes.
 */
uint32_t
vm_agent_task_current(
	struct vm_agent *agent)
{
	uint32_t task;

	/* The number the agent's thread published. */
	task = portable_atomic_load(&agent->task, PORTABLE_ACQUIRE);

	/* Succeeded: the task that runs now, or 0. */
	return task;
}

/*
 * Reports whether the agent's thread runs a task (1) or not (0), from any
 * thread: *task the running task's number (what
 * vm_agent_request_termination takes) and *milliseconds how long it has
 * run, both 0 between tasks.
 */
int
vm_agent_task_since(
	struct vm_agent *agent,
	uint32_t *task,
	uint32_t *milliseconds)
{
	uint64_t since;
	uint32_t now;

	/* The number and the moment, as one word. */
	since = portable_atomic_load(&agent->since, PORTABLE_ACQUIRE);
	*task = (uint32_t)since;
	*milliseconds = 0U;
	if (since == 0U)
		return 0;

	/* How long, on the clock cut as the moment was (the difference survives the cut). */
	now = (uint32_t)(wb_os_monotonic_ns() / 1000000U);
	*milliseconds = now - (uint32_t)(since >> 32);

	/* Succeeded: a task runs. */
	return 1;
}

/*
 * Has the agent run its units of work (vm_agent_unit_begin) and tell each
 * one's length to a hook when it ends, or none again (NULL).  Set before
 * the agent's first task.
 */
void
vm_agent_set_unit_hook(
	struct vm_agent *agent,
	vm_unit_hook hook,
	void *context)
{
	/* The hook, and what it is given. */
	agent->unit_hook = hook;
	agent->unit_context = context;
}

/*
 * Begins a unit of work of the agent's thread (a timer's callback, a
 * network callback, an event's dispatch, a microtask checkpoint, or with
 * weak a phase of the round that runs the units: the layout, the parse):
 * a task of its own, numbered and timed, so that the long one is told from
 * the many.  A unit begun inside a task (another unit, or one the caller
 * began with vm_agent_task_begin) is part of it and is no task of its own,
 * but for a phase, which ends where a unit begins in it (what it ran so
 * far is told) and goes on, as a new task, when that unit ends.  An agent
 * with no hook runs no units.
 * Returns the agent when the unit began (vm_agent_unit_end takes it), else
 * NULL.
 */
struct vm_agent *
vm_agent_unit_begin(
	struct vm_agent *agent,
	int weak)
{
	/* An agent that counts no units. */
	if (agent->unit_hook == NULL)
		return NULL;

	/* Inside a task: part of it, unless a phase gives way to a unit. */
	if (vm_agent_task_current(agent) != 0U) {
		if (agent->unit_weak == 0U || weak)
			return NULL;
		heap_unit_noted(agent);
		vm_agent_task_end(agent);
		agent->unit_resume = 1U;
		agent->unit_weak = 0U;
	} else {
		agent->unit_weak = 0U;
		agent->unit_resume = 0U;
		if (weak)
			agent->unit_weak = 1U;
	}

	/* The unit's task, timed. */
	agent->unit_started_ns = wb_os_monotonic_ns();
	vm_agent_task_begin(agent);

	/* Succeeded: the unit runs. */
	return agent;
}

/*
 * Ends the unit vm_agent_unit_begin began (NULL: none began, nothing
 * ends): its length is told, and the phase it interrupted goes on.
 */
void
vm_agent_unit_end(
	struct vm_agent *began)
{
	/* A unit that did not begin. */
	if (began == NULL)
		return;

	/* The length, and the task goes. */
	heap_unit_noted(began);
	vm_agent_task_end(began);
	began->unit_weak = 0U;

	/* The phase this unit interrupted goes on as a task of its own. */
	if (began->unit_resume != 0U) {
		began->unit_resume = 0U;
		began->unit_weak = 1U;
		began->unit_started_ns = wb_os_monotonic_ns();
		vm_agent_task_begin(began);
	}
}

/*
 * Asks the agent's task numbered task to end, from any thread.  The task
 * leaves with VM_TERMINATED at the engine's next look; a number that is
 * not the running task's (it ended, or another began) ends nothing, and 0
 * asks nothing.
 */
void
vm_agent_request_termination(
	struct vm_agent *agent,
	uint32_t task)
{
	/* No task is no request. */
	if (task == 0U || task == VM_AGENT_DEADLINE)
		return;

	/* The request, which the agent's thread reads at its next look. */
	portable_atomic_store(&agent->terminate, task, PORTABLE_RELAXED);
}

/*
 * Gives the running task of the agent's thread a deadline so many
 * milliseconds from now (an unload handler's time): the engine's looks then
 * read the clock, and the task leaves with VM_TERMINATED at it.  For the
 * agent's thread, inside a task; the task's end clears it.
 */
void
vm_agent_set_deadline(
	struct vm_agent *agent,
	uint32_t milliseconds)
{
	uint32_t expected;

	/* The moment, and the mark that sends the engine's looks to it (unless a request is there already). */
	agent->deadline_ns = wb_os_monotonic_ns() + (uint64_t)milliseconds * 1000000U;
	expected = 0U;
	(void)portable_atomic_compare_exchange(&agent->terminate, &expected, VM_AGENT_DEADLINE, 0, PORTABLE_RELAXED,
	    PORTABLE_RELAXED);
}

/*
 * Takes the deadline of the running task away (its handler ended in time).
 * For the agent's thread.
 */
void
vm_agent_clear_deadline(
	struct vm_agent *agent)
{
	uint32_t expected;

	/* No deadline, and the mark goes unless a request replaced it. */
	agent->deadline_ns = 0;
	expected = VM_AGENT_DEADLINE;
	(void)portable_atomic_compare_exchange(&agent->terminate, &expected, 0U, 0, PORTABLE_RELAXED, PORTABLE_RELAXED);
}

/*
 * Reports whether the running task's deadline has come (1) or not, or there
 * is none (0).  For the agent's thread.
 */
int
vm_agent_deadline_passed(
	struct vm_agent *agent)
{
	uint64_t now;

	/* No deadline never passes. */
	if (agent->deadline_ns == 0U)
		return 0;

	/* The clock against it. */
	now = wb_os_monotonic_ns();
	if (now < agent->deadline_ns)
		return 0;

	/* The deadline has come. */
	return 1;
}

/*
 * Has the heap's tasks run in an agent its user shares among heaps (the
 * pages of a view), or in its own again (NULL).  The agent must outlive
 * the heap's use of it.
 */
void
vm_heap_set_agent(
	struct vm_heap *heap,
	struct vm_agent *agent)
{
	/* The shared agent, or the heap's own. */
	heap->agent = &heap->own_agent;
	if (agent != NULL)
		heap->agent = agent;
}

/* Reports the agent the heap's tasks run in. */
struct vm_agent *
vm_heap_agent(
	struct vm_heap *heap)
{
	/* The agent in use. */
	return heap->agent;
}

/* Begins a task in the heap's agent (vm_agent_task_begin). */
uint32_t
vm_heap_task_begin(
	struct vm_heap *heap)
{
	uint32_t task;

	/* The agent's next task. */
	task = vm_agent_task_begin(heap->agent);

	/* Succeeded: its number. */
	return task;
}

/* Ends the task of the heap's agent (vm_agent_task_end). */
void
vm_heap_task_end(
	struct vm_heap *heap)
{
	/* The agent's task ends. */
	vm_agent_task_end(heap->agent);
}

/* Reports the task the heap's agent runs, from any thread (vm_agent_task_current). */
uint32_t
vm_heap_task_current(
	struct vm_heap *heap)
{
	uint32_t task;

	/* The agent's number. */
	task = vm_agent_task_current(heap->agent);

	/* Succeeded: the task, or 0. */
	return task;
}

/* Asks the task of the heap's agent to end, from any thread (vm_agent_request_termination). */
void
vm_heap_request_termination(
	struct vm_heap *heap,
	uint32_t task)
{
	/* The agent's request. */
	vm_agent_request_termination(heap->agent, task);
}

/*
 * Reports VM_TERMINATED when the task the heap's thread runs is asked to
 * end, 0 otherwise.  For the heap's thread: the native functions that run
 * long without calling scripts call it now and then.
 */
int
vm_heap_check_termination(
	struct vm_heap *heap)
{
	int status;

	/* The engine's own look. */
	status = vm_termination_poll(heap);
	if (status != 0)
		return status;

	/* Succeeded: the task goes on. */
	return 0;
}

/*
 * Counts one step of a long native function (an element of a sort, of
 * JSON or of an array method's walk, a copy of a string) and, every few
 * thousand steps, reports VM_TERMINATED when the task was asked to end.
 * For the heap's thread; 0 when the task goes on.
 */
int
vm_heap_count_step(
	struct vm_heap *heap)
{
	int status;

	/* Most steps only count. */
	heap->steps++;
	if ((heap->steps & VM_STEPS_MASK) != 0U)
		return 0;

	/* Now and then, the look. */
	status = vm_termination_poll(heap);
	if (status != 0)
		return status;

	/* Succeeded: the task goes on. */
	return 0;
}

/* Finds the smallest size class that holds size bytes; returns 0 when the cell is large. */
static int
heap_size_class(
	size_t size,
	unsigned *size_class)
{
	unsigned index;

	/* A size past the largest class is a large cell. */
	if (size > VM_SMALL_MAX)
		return 0;

	/* Walks the classes from the smallest. */
	for (index = 0; index < VM_SIZE_CLASSES; index++) {
		/* Stops at the first class big enough. */
		if (heap_class_sizes[index] >= size) {
			*size_class = index;
			return 1;
		}
	}

	/* The largest class is VM_SMALL_MAX, so this is not reached. */
	return 0;
}

/*
 * Tells how many bytes a cell of the given size occupies: the size of the
 * smallest class that holds it when it is small, else the size itself.
 * Allocates nothing and never collects.
 */
size_t
vm_heap_cell_size(
	size_t size)
{
	unsigned size_class;

	/* A small cell takes the whole of its class. */
	if (heap_size_class(size, &size_class))
		return heap_class_sizes[size_class];

	/* A large cell is exactly its size. */
	return size;
}

/* Adds a block for a size class and kind and puts all its cells on the free list for them. */
static int
heap_add_block(
	struct vm_heap *heap,
	unsigned size_class,
	unsigned eager)
{
	struct vm_block *block;
	void *memory;
	uint32_t index;
	int error;

	/* Takes an aligned block, so a cell's block is its address rounded down. */
	error = wb_os_aligned_alloc(VM_BLOCK_SIZE, VM_BLOCK_SIZE, &memory);
	if (error != 0)
		return ENOMEM;
	block = memory;

	/* Describes the block's cells; every card starts clean. */
	memset(block, 0, sizeof(*block));
	memset(block->cards, VM_HEAP_CARD_CLEAN, sizeof(block->cards));
	block->clean = 1U;
	block->cell_size = heap_class_sizes[size_class];
	block->cell_recip = VM_CELL_RECIP(block->cell_size);
	block->first_offset = (uint32_t)((sizeof(*block) + VM_CELL_ALIGN - 1U) & ~(size_t)(VM_CELL_ALIGN - 1U));
	block->cell_count = (VM_BLOCK_SIZE - block->first_offset) / block->cell_size;
	block->size_class = size_class;
	block->eager = eager;
	block->finalizes = 1U;

	/* The pins, which only the collections that move old cells read. */
	if (heap->move_stress) {
		error = heap_alloc_pins(block);
		if (error != 0) {
			wb_os_aligned_free(block);
			return error;
		}
	}

	/* Makes the block findable from a stack word. */
	error = heap_block_set_insert(heap, block);
	if (error != 0) {
		heap_free_pins(block);
		wb_os_aligned_free(block);
		return error;
	}

	/* Links the block and widens the range of cell addresses. */
	block->next = heap->blocks;
	heap->blocks = block;
	heap->block_count++;
	heap_note_range(heap, (uintptr_t)block, (uintptr_t)block + VM_BLOCK_SIZE);
	wb_stats_memory_add(WB_MEMORY_JS, (int64_t)VM_BLOCK_SIZE);

	/* Chains the cells onto the free list, the lowest address first. */
	index = block->cell_count;
	while (index > 0) {
		index--;
		*(void **)heap_block_cell(block, index) = heap->free_lists[eager][size_class];
		heap->free_lists[eager][size_class] = heap_block_cell(block, index);
	}

	/* Succeeded: the class has free cells. */
	return 0;
}

/* Adds a block to the set of block addresses, growing the set when it is half full. */
static int
heap_block_set_insert(
	struct vm_heap *heap,
	struct vm_block *block)
{
	struct vm_block **old_set;
	size_t old_capacity;
	size_t capacity;
	size_t slot;
	size_t index;
	int error;

	/* Grows the set when adding would fill more than half of it. */
	if ((heap->block_count + 1U) * 2U > heap->block_set_capacity) {
		old_set = heap->block_set;
		old_capacity = heap->block_set_capacity;
		capacity = old_capacity * 2U;
		if (capacity < HEAP_BLOCK_SET_MIN)
			capacity = HEAP_BLOCK_SET_MIN;

		/* Takes the larger, empty set; the old one stays in use if that fails. */
		heap->block_set = calloc(capacity, sizeof(*heap->block_set));
		if (heap->block_set == NULL) {
			heap->block_set = old_set;
			return ENOMEM;
		}

		/* Publishes the larger set's size. */
		heap->block_set_capacity = capacity;

		/* Moves the known blocks into the larger set. */
		for (index = 0; index < old_capacity; index++) {
			/* Empty slots carry nothing over. */
			if (old_set[index] == NULL)
				continue;

			/* Puts the block in the first free slot from its hash. */
			slot = ((uintptr_t)old_set[index] / VM_BLOCK_SIZE) & (capacity - 1U);
			while (heap->block_set[slot] != NULL)
				slot = (slot + 1U) & (capacity - 1U);
			heap->block_set[slot] = old_set[index];
		}

		/* Frees the old set. */
		free(old_set);
	}

	/* Puts the block in the first free slot from its hash. */
	slot = ((uintptr_t)block / VM_BLOCK_SIZE) & (heap->block_set_capacity - 1U);
	while (heap->block_set[slot] != NULL)
		slot = (slot + 1U) & (heap->block_set_capacity - 1U);
	heap->block_set[slot] = block;

	/* Succeeded: the block is findable. */
	error = 0;
	return error;
}

/* Rebuilds the block-address set from the list of blocks (after blocks were freed). */
static int
heap_rebuild_block_set(
	struct vm_heap *heap)
{
	struct vm_block *block;
	size_t count;
	int error;

	/* Empties the set and forgets the count, which the inserts rebuild. */
	if (heap->block_set != NULL)
		memset(heap->block_set, 0, heap->block_set_capacity * sizeof(*heap->block_set));
	count = heap->block_count;
	heap->block_count = 0;

	/* Inserts every block that is left. */
	for (block = heap->blocks; block != NULL; block = block->next) {
		error = heap_block_set_insert(heap, block);
		if (error != 0)
			return error;

		/* Counts the block again. */
		heap->block_count++;
	}

	/* Succeeded: the set matches the list again. */
	assert(heap->block_count == count);
	return 0;
}

/* Allocates a large cell in an allocation of its own and records it in address order. */
static void *
heap_alloc_large(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	size_t size)
{
	struct vm_large **grown;
	struct vm_large *large;
	struct vm_cell *cell;
	size_t capacity;
	size_t position;
	void *memory;
	int error;

	/*
	 * A type whose cells refer to others (it has a trace) gets a large cell
	 * only when it says its cells may be large: the write barrier finds such
	 * an owner's card by its type.  A cell without a trace is never an owner.
	 */
	if (type != NULL && type->trace != NULL && (type->flags & VM_CELL_SIZED) == 0U) {
		fprintf(stderr, "browser: a large cell of type %s, which is not VM_CELL_SIZED\n", type->name);
		abort();
	}

	/* Refuses a size whose header would overflow it. */
	if (size > (size_t)-1 - HEAP_LARGE_HEADER)
		return NULL;

	/* Makes room in the sorted list first, so nothing needs undoing after the allocation. */
	if (heap->large_count == heap->large_capacity) {
		capacity = heap->large_capacity * 2U;
		if (capacity < 16U)
			capacity = 16U;

		/* Moves the list to larger storage. */
		grown = realloc(heap->large, capacity * sizeof(*grown));
		if (grown == NULL)
			return NULL;

		/* Publishes the larger list. */
		heap->large = grown;
		heap->large_capacity = capacity;
	}

	/* Takes the memory, aligned for a cell after the header. */
	error = wb_os_aligned_alloc(VM_CELL_ALIGN, HEAP_LARGE_HEADER + size, &memory);
	if (error != 0)
		return NULL;
	large = memory;
	memset(large, 0, HEAP_LARGE_HEADER + size);
	large->size = size;
	large->card = VM_HEAP_CARD_CLEAN;
	wb_stats_memory_add(WB_MEMORY_JS, (int64_t)(HEAP_LARGE_HEADER + size));
	cell = heap_large_cell(large);

	/* Inserts the cell in address order. */
	position = heap->large_count;
	while (position > 0 && heap->large[position - 1U] > large) {
		heap->large[position] = heap->large[position - 1U];
		position--;
	}

	/* Records the cell at its place. */
	heap->large[position] = large;
	heap->large_count++;

	/* Widens the range of cell addresses and counts the bytes. */
	heap_note_range(heap, (uintptr_t)cell, (uintptr_t)cell + size);
	heap->live_bytes += size;
	heap->live_cells++;
	heap->allocated_since += size;

	/* Succeeded: the large cell is zero apart from its type. */
	return cell;
}

/* Widens the range of addresses any cell may have. */
static void
heap_note_range(
	struct vm_heap *heap,
	uintptr_t start,
	uintptr_t end)
{
	/* Lowers the low end and raises the high end as needed. */
	if (start < heap->lowest)
		heap->lowest = start;
	if (end > heap->highest)
		heap->highest = end;
}

/*
 * Clears every mark left from the last collection.
 */
void
heap_clear_marks(
	struct vm_heap *heap)
{
	struct vm_block *block;
	size_t index;

	/* The old blocks. */
	for (block = heap->blocks; block != NULL; block = block->next) {
		memset(block->marked, 0, sizeof(block->marked));
		block->live = 0;
	}

	/* The young blocks. */
	for (index = 0; index < heap->pool_count; index++) {
		block = heap_pool_block(heap, (uint32_t)index);
		if (block->role == VM_ROLE_FREE)
			continue;
		memset(block->marked, 0, sizeof(block->marked));
		block->live = 0;
	}

	/* The large cells. */
	for (index = 0; index < heap->large_count; index++)
		heap->large[index]->marked = 0;
}

/*
 * Marks the atoms, which live as long as the heap, from a slot of their
 * table on.
 *
 * Goes on until the table's end or, when until_ns is not 0, until that time
 * (wb_os_monotonic_ns).  *cursor is left at the slot to go on from.  Reports
 * whether slots are left.
 */
int
heap_mark_atoms(
	struct vm_heap *heap,
	size_t *cursor,
	uint64_t until_ns)
{
	size_t step;

	/* Without a bound the whole table is one step. */
	step = heap->atoms.capacity;
	if (until_ns != 0)
		step = HEAP_ATOM_STEP;

	/* Marks step by step, and looks at the clock after each. */
	while (*cursor < heap->atoms.capacity) {
		*cursor = vm_atom_table_trace(heap, *cursor, step);
		if (until_ns != 0 && wb_os_monotonic_ns() >= until_ns)
			break;
	}

	/* Whether the time ended before the table. */
	return *cursor < heap->atoms.capacity;
}

/*
 * Marks from everything the heap holds but its atoms and the stack: the root
 * slots, the kept code, the jobs and the tracers.
 */
void
heap_mark_root_set(
	struct vm_heap *heap)
{
	struct vm_tracer_entry *entries;
	struct vm_cell ***slots;
	size_t index;

	/* Visits the cells in the root slots. */
	slots = heap->roots.items;
	for (index = 0; index < heap->roots.count; index++)
		vm_heap_visit(heap, slots[index]);

	/* The slots C code keeps its values in. */
	heap_pins_visit(heap);

	/* The compiled sources kept for the realms of this heap (code is never moved). */
	for (index = 0; index < VM_KEPT_CODE_MAX; index++) {
		if (heap->kept_codes[index] != NULL)
			vm_heap_mark(heap, &heap->kept_codes[index]->cell);
	}

	/* The agent's microtasks and the realms with rejections waiting. */
	vm_jobs_trace(heap);

	/* Lets each subsystem mark the cells it holds. */
	entries = heap->tracers.items;
	for (index = 0; index < heap->tracers.count; index++) {
		heap->tracing_tracer = entries[index].tracer;
		entries[index].tracer(heap, entries[index].context);
	}
	heap->tracing_tracer = NULL;
}

/*
 * Marks every cell a word of the C stack points into, from this frame to the
 * stack base.
 */
PORTABLE_NOINLINE void
heap_scan_stack(
	struct vm_heap *heap)
{
	const unsigned char *here;
	const unsigned char *low;
	const unsigned char *high;

	/* Without a base there is no stack to scan. */
	if (heap->stack_base == NULL)
		return;

	/*
	 * The stack runs between this frame and the base, whichever way it grows.
	 * The frame address is taken rather than a local's, which a sanitizer may
	 * move to a stack of its own; the locals of the frames in the range that
	 * the sanitizer did move are followed by heap_scan_range.
	 */
	here = PORTABLE_FRAME_ADDRESS();
	low = here;
	high = heap->stack_base;
	if (low > high) {
		low = heap->stack_base;
		high = here;
	}

	/* Marks from each word in the range. */
	heap_scan_range(heap, low, high);
}

/*
 * Marks every cell a word in [low, high) points into.
 *
 * The words read are other functions' frames, which the address sanitizer
 * would call out of bounds and the thread sanitizer would watch for no
 * use (they are the scanning thread's own); the scan is exempt from both.
 */
PORTABLE_NO_SANITIZE_SCAN
static void
heap_scan_range(
	struct vm_heap *heap,
	const unsigned char *low,
	const unsigned char *high)
{
	const unsigned char *cursor;
	uintptr_t word;
	int keeps;
#if HEAP_FAKE_FRAMES
	void *fake_stack;

	/* The sanitizer's stack of fake frames, if this thread has one. */
	fake_stack = __asan_get_current_fake_stack();
#endif

	/* Rounds the start up to a word boundary. */
	cursor = (const unsigned char *)(((uintptr_t)low + sizeof(uintptr_t) - 1U) & ~(uintptr_t)(sizeof(uintptr_t) - 1U));

	/* Reads every aligned word and marks the cell it points into. */
	while (cursor + sizeof(uintptr_t) <= high) {
		word = *(const uintptr_t *)cursor;
		keeps = 1;
#if VM_GC_TEST_STACK
		/* The test of moving may have the stack keep no cell of some kinds. */
		if (heap->move_blind != 0U)
			keeps = !heap_stack_blind(heap, word);
#endif
		if (keeps)
			vm_heap_mark_word(heap, word);
#if HEAP_FAKE_FRAMES
		/* A word that points into a fake frame of a live function leads to the locals kept there. */
		if (fake_stack != NULL)
			heap_scan_fake_frame(heap, fake_stack, word, low, high);
#endif
		cursor += sizeof(uintptr_t);
	}
}

#if HEAP_FAKE_FRAMES
/*
 * Marks every cell a word of the fake frame the word points into points into.
 *
 * Only a frame whose real frame lies in [low, high) is read, which leaves out
 * the old fake frames of functions that have returned.  The words read are
 * the sanitizer's own memory, redzones among them; the scan is exempt.
 */
PORTABLE_NO_SANITIZE_SCAN
static void
heap_scan_fake_frame(
	struct vm_heap *heap,
	void *fake_stack,
	uintptr_t word,
	const unsigned char *low,
	const unsigned char *high)
{
	void *real;
	void *frame_low;
	void *frame_high;
	const unsigned char *cursor;
	const unsigned char *end;
	int keeps;

	/* Takes only a word that points into a fake frame. */
	frame_low = NULL;
	frame_high = NULL;
	real = __asan_addr_is_in_fake_stack(fake_stack, (void *)word, &frame_low, &frame_high);
	if (real == NULL)
		return;

	/* Takes only a frame of a function still running on the scanned stack. */
	if ((uintptr_t)real < (uintptr_t)low || (uintptr_t)real > (uintptr_t)high)
		return;

	/* Reads every aligned word of the frame and marks the cell it points into. */
	cursor = (const unsigned char *)(((uintptr_t)frame_low + sizeof(uintptr_t) - 1U) & ~(uintptr_t)(sizeof(uintptr_t) - 1U));
	end = (const unsigned char *)frame_high;
	while (cursor + sizeof(uintptr_t) <= end) {
		keeps = 1;
#if VM_GC_TEST_STACK
		/* The same as for the words of the stack itself. */
		if (heap->move_blind != 0U)
			keeps = !heap_stack_blind(heap, *(const uintptr_t *)cursor);
#endif
		if (keeps)
			vm_heap_mark_word(heap, *(const uintptr_t *)cursor);
		cursor += sizeof(uintptr_t);
	}
}
#endif

/*
 * Doubles the room of the mark stack for a cell that was just marked.
 * Reports 0 without memory: the cell's block, or the large cell, is then
 * chained for heap_drain, which finds the cell by its mark.  Once refused, no
 * more is asked for until the weak cells are settled, as each refusal may
 * take the system long.
 */
int
heap_mark_grow(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_cell **items;
	struct vm_block *block;
	struct vm_large *large;

	/* Asks for the larger stack, and keeps the one there is when it is refused. */
	if (!heap->mark_full) {
		items = realloc(heap->mark_items, heap->mark_capacity * 2U * sizeof(*items));
		if (items != NULL) {
			heap->mark_items = items;
			heap->mark_capacity *= 2U;
			return 1;
		}
		heap->mark_full = 1;
	}

	/* The drain is to look for the cell in its block, which is chained once. */
	block = heap_block_of(heap, (uintptr_t)cell);
	if (block != NULL) {
		if (!block->lost) {
			block->lost = 1;
			block->lost_next = heap->lost_blocks;
			heap->lost_blocks = block;
		}
		return 0;
	}

	/* A large cell is marked once, so it is not chained yet. */
	large = heap_large_of(heap, (uintptr_t)cell);
	large->lost_next = heap->lost_large;
	heap->lost_large = large;
	return 0;
}

/*
 * Traces the marked cells until no cell waits.
 *
 * When cells were marked without room on the stack, the marked cells of
 * their blocks are traced again (heap_trace_lost), which allocates nothing.
 */
void
heap_drain(
	struct vm_heap *heap)
{
	/* Traces what is on the stack, then what found no room there. */
	(void)heap_trace_queued(heap);
	(void)heap_trace_lost(heap);
}

/*
 * Traces the cells that were marked without room on the mark stack, and what
 * they reach, until none is left; reports whether there was one.
 *
 * Which cells of a block they are is not known, so all its marked cells are
 * traced again.  A block leaves the chain before that and joins it again when
 * another of its cells finds no room meanwhile.  A cell is marked once, so
 * this ends, and the other blocks are not looked at: a block is traced again
 * at most as many times as it has cells, however long the heap's lists are.
 */
static int
heap_trace_lost(
	struct vm_heap *heap)
{
	struct vm_block *block;
	struct vm_large *large;
	int marked;

	/* The blocks first, then a large cell, which may bring blocks again. */
	marked = 0;
	for (;;) {
		block = heap->lost_blocks;
		large = heap->lost_large;
		if (block != NULL) {
			heap->lost_blocks = block->lost_next;
			block->lost = 0;
			(void)heap_trace_block(heap, block);
		} else if (large != NULL) {
			heap->lost_large = large->lost_next;
			(void)heap_trace_again(heap, heap_large_cell(large));
		} else {
			break;
		}
		marked = 1;
	}
	return marked;
}

/* Traces the cells on the mark stack, and those they reach, until it is empty; reports how many it traced. */
static size_t
heap_trace_queued(
	struct vm_heap *heap)
{
	struct vm_cell *cell;
	size_t traced;

	/* Takes the most recently marked cell and lets its type mark what it refers to. */
	heap->tracing = NULL;
	traced = 0;
	while (heap->mark_count > 0) {
		cell = heap->mark_items[--heap->mark_count];
		traced++;

		/* Marks the values of the ephemerons that waited for this cell as their key. */
		if (heap->ephemeron_indexing)
			heap_ephemeron_fire(heap, cell);

		/* Lets the cell mark what it refers to. */
		if (cell->type != NULL && cell->type->trace != NULL) {
			heap->tracing = cell;
			cell->type->trace(heap, cell);
		}
	}
	heap->tracing = NULL;
	return traced;
}

/*
 * Settles the cells with weak references.
 *
 * Each round lets every one of them mark what its marked keys keep and traces
 * that, until a round marks nothing; a cell reached in a round joins the
 * next.  A chain of ephemerons laid out against the order of the rounds would
 * take a round per link, so after a few rounds the heap indexes the entries
 * that wait for an unmarked key: one more visit builds the index, and the
 * drain then marks each value as its key is traced, which takes time
 * proportional to the cells and the entries.  When the cells that remain
 * have been settled, each drops what its unmarked keys held, before the sweep
 * frees them.  Without memory for the list of them, every marked cell is
 * traced again for each of these steps, which hands them over once more.
 *
 * A cell may be handed over, and so visited and cleared, more than once: by a
 * tracer and by its own trace, and by its trace again when the mark stack had
 * no memory.  The second time finds nothing unmarked left to drop.
 */
void
heap_settle_weak(
	struct vm_heap *heap)
{
	struct vm_weak_entry *entry;
	size_t index;
	size_t first;
	unsigned rounds;
	int was_indexing;
	int marked;

	/* Runs the rounds, unless the list is not whole; the cells before first have been visited since the index was started. */
	first = 0;
	rounds = 0;
	while (!heap->weak_lost) {
		/* Lets each cell not visited yet mark the values of its marked keys. */
		was_indexing = heap->ephemeron_indexing;
		for (index = first; index < heap->weak.count; index++) {
			entry = wb_vector_at(&heap->weak, index);
			entry->type->visit(heap, entry->cell);
		}

		/* The next round visits what the drain adds when indexing, and every cell otherwise. */
		first = 0;
		if (heap->ephemeron_indexing)
			first = heap->weak.count;

		/* An index given up for lack of memory leaves the entries unindexed, so every cell is visited again. */
		if (was_indexing && !heap->ephemeron_indexing)
			continue;

		/* Ends when the visit marked nothing: no value waits to be traced. */
		if (heap->mark_count == 0)
			break;

		/* Traces what the visit marked; the cells it reaches may add weak cells. */
		heap_drain(heap);
		rounds++;

		/* Starts the index once the plain rounds have run a few times. */
		if (rounds == HEAP_WEAK_ROUNDS) {
			heap->ephemeron_indexing = 1;
			first = 0;
		}
	}

	/* The index has done its work. */
	heap_ephemeron_release(heap);

	/*
	 * Without the list, a walk has the weak cells visited, with the index
	 * from its start: every entry whose key is unmarked waits for it then, so
	 * one walk is enough.  Without memory for the index, walks go on until
	 * one marks nothing.  One more has the cells cleared.
	 */
	if (heap->weak_lost) {
		wb_vector_clear(&heap->weak);
		heap->weak_walk = HEAP_WEAK_VISIT;
		heap->ephemeron_indexing = 1;
		do {
			marked = heap_trace_live(heap);
		} while (marked && !heap->ephemeron_indexing);
		heap_ephemeron_release(heap);
		heap->weak_walk = HEAP_WEAK_CLEAR;
		(void)heap_trace_live(heap);
		heap->weak_walk = HEAP_WEAK_LIST;
	}

	/* Drops what the keys that stayed unmarked held. */
	for (index = 0; index < heap->weak.count; index++) {
		entry = wb_vector_at(&heap->weak, index);
		entry->type->clear(heap, entry->cell);
	}
	wb_vector_clear(&heap->weak);

	/* No marked cell is left untraced, and the next collection may have the memory. */
	assert(heap->lost_blocks == NULL && heap->lost_large == NULL);
	heap->mark_full = 0;
	heap->weak_lost = 0;
}

/*
 * Gives the bucket of the index that a key's address falls in.
 */
size_t
heap_ephemeron_bucket(
	const struct vm_heap *heap,
	const struct vm_cell *key)
{
	uint64_t bits;

	/* Mixes the address, whose low bits are all alike. */
	bits = (uint64_t)(uintptr_t)key;
	bits ^= bits >> 33;
	bits *= 0xff51afd7ed558ccdULL;
	bits ^= bits >> 33;

	/* Succeeded: the bucket among a power of two of them. */
	return (size_t)bits & (heap->ephemeron_bucket_count - 1U);
}

/*
 * Makes room in the index for twice as many entries and re-chains them.
 *
 * Reports 0 when the memory could not be had; the index then stays as it was
 * (with room it may not have used) and the caller stops indexing.
 */
int
heap_ephemeron_grow(
	struct vm_heap *heap)
{
	struct vm_ephemeron *entries;
	uint32_t *heads;
	size_t capacity;
	size_t bucket_count;
	size_t index;
	size_t bucket;

	/* Chooses the new size, and refuses one an index cannot address. */
	capacity = 1024U;
	if (heap->ephemeron_capacity != 0)
		capacity = heap->ephemeron_capacity * 2U;
	if (capacity > HEAP_EPHEMERON_MAX)
		return 0;
	bucket_count = capacity * 2U;

	/* Allocates the entries. */
	entries = realloc(heap->ephemerons, capacity * sizeof(*entries));
	if (entries == NULL)
		return 0;
	heap->ephemerons = entries;

	/* Allocates the chains' heads, without which the entries' room is not counted. */
	heads = malloc(bucket_count * sizeof(*heads));
	if (heads == NULL)
		return 0;
	free(heap->ephemeron_heads);
	heap->ephemeron_heads = heads;
	heap->ephemeron_bucket_count = bucket_count;
	heap->ephemeron_capacity = capacity;

	/* Empties every chain. */
	for (index = 0; index < bucket_count; index++)
		heads[index] = UINT32_MAX;

	/* Chains again each entry still waiting for its key. */
	for (index = 0; index < heap->ephemeron_count; index++) {
		if (entries[index].key == NULL)
			continue;
		bucket = heap_ephemeron_bucket(heap, entries[index].key);
		entries[index].next = heads[bucket];
		heads[bucket] = (uint32_t)index;
	}

	/* Succeeded: the index has room. */
	return 1;
}

/*
 * Marks the values of the entries waiting for a cell that was just reached,
 * once each.
 */
void
heap_ephemeron_fire(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_ephemeron *entry;
	size_t bucket;
	uint32_t index;

	/* An index with no entry has no chains. */
	if (heap->ephemeron_count == 0)
		return;

	/* Walks the chain the cell's address falls in. */
	bucket = heap_ephemeron_bucket(heap, cell);
	index = heap->ephemeron_heads[bucket];
	while (index != UINT32_MAX) {
		entry = &heap->ephemerons[index];
		index = entry->next;
		if (entry->key != cell)
			continue;

		/* The key is reached, so its value is too (it may move: the weak type's update fixes its slot); the entry is spent. */
		entry->key = NULL;
		if (vm_value_is_cell(entry->value))
			heap_mark_cell(heap, vm_value_as_cell(entry->value), HEAP_REACH_PRECISE);
	}
}

/*
 * Frees the index and ends the indexing, so that a collection starts with
 * none.
 */
void
heap_ephemeron_release(
	struct vm_heap *heap)
{
	/* Frees the entries and the chains' heads. */
	free(heap->ephemerons);
	free(heap->ephemeron_heads);

	/* Leaves the index empty. */
	heap->ephemerons = NULL;
	heap->ephemeron_heads = NULL;
	heap->ephemeron_count = 0;
	heap->ephemeron_capacity = 0;
	heap->ephemeron_bucket_count = 0;
	heap->ephemeron_indexing = 0;
}

/*
 * Frees every unmarked cell and recounts the live bytes.
 */
void
heap_sweep(
	struct vm_heap *heap)
{
	/* Starts the counts from nothing; the sweeps add up what stays. */
	heap->live_bytes = 0;
	heap->live_cells = 0;

	/* Sweeps the small and the large cells, and the young cells that stayed young (the pinned ones). */
	heap_sweep_blocks(heap);
	heap_sweep_large(heap);
	heap_sweep_young(heap);
}

/* Sweeps the blocks: finalizes dead cells, frees empty blocks, rebuilds the free lists. */
static void
heap_sweep_blocks(
	struct vm_heap *heap)
{
	struct vm_block **link;
	struct vm_block *block;
	struct vm_cell *cell;
	uint32_t index;
	unsigned size_class;
	size_t deferred_blocks;
	size_t deferred_bytes;
	int freed_block;
	int in_use;
	int marked;
	int error;

	/* The free lists of the eager blocks are rebuilt from the blocks that stay; the lazy blocks give theirs when swept. */
	for (size_class = 0; size_class < VM_SIZE_CLASSES; size_class++) {
		heap->free_lists[0][size_class] = NULL;
		heap->free_lists[1][size_class] = NULL;
		heap->unswept[size_class] = NULL;
	}
	heap->unswept_blocks = 0;
	deferred_blocks = 0;
	deferred_bytes = 0;

	/* The chain of the blocks with a dirty card is made anew, of those that stay. */
	heap->dirty_blocks = NULL;

	/* Walks the blocks, keeping the link to each so an empty one can be unlinked. */
	freed_block = 0;
	link = &heap->blocks;
	while (*link != NULL) {
		block = *link;

		/*
		 * A lazy block keeps its dead cells for later: the mark counted the
		 * live ones.  A block with no dead cell and no free cell is done.
		 */
		if (!block->eager) {
			block->dead = block->used - block->live;
			block->used = block->live;
			heap->freed_cells += block->dead;
			heap->live_bytes += (size_t)block->used * block->cell_size;
			heap->live_cells += block->used;
			link = &block->next;
			if (!block->clean)
				heap_dirty_block(heap, block);
			if (block->dead == 0U && block->used == block->cell_count) {
				block->state = VM_BLOCK_SWEPT;
				continue;
			}
			block->state = VM_BLOCK_UNSWEPT;
			block->unswept_next = heap->unswept[block->size_class];
			heap->unswept[block->size_class] = block;
			heap->unswept_blocks++;
			deferred_blocks++;
			deferred_bytes += (size_t)block->dead * block->cell_size;
			continue;
		}
		block->used = 0;

		/* Finalizes the cells in use that were not marked. */
		for (index = 0; index < block->cell_count; index++) {
			/* A free cell has nothing to finalize. */
			in_use = heap_bit(block->allocated, index);
			if (!in_use)
				continue;

			/* A marked cell stays. */
			marked = heap_bit(block->marked, index);
			if (marked) {
				block->used++;
				continue;
			}

			/* A dead cell is finalized and forgotten. */
			cell = (struct vm_cell *)heap_block_cell(block, index);
			if (cell->type != NULL && cell->type->finalize != NULL)
				cell->type->finalize(heap, cell);
			heap_clear_bit(block->allocated, index);
			heap->freed_cells++;
		}

		/* A block with no cell left goes back to the system. */
		if (block->used == 0) {
			*link = block->next;
			heap->block_count--;
			heap_free_pins(block);
			wb_os_aligned_free(block);
			wb_stats_memory_add(WB_MEMORY_JS, -(int64_t)VM_BLOCK_SIZE);
			freed_block = 1;
			continue;
		}

		/* Chains the block's free cells onto its class's list, the lowest address first. */
		index = block->cell_count;
		while (index > 0) {
			index--;
			in_use = heap_bit(block->allocated, index);
			if (in_use)
				continue;

			/* Pushes the free cell onto the list. */
			*(void **)heap_block_cell(block, index) = heap->free_lists[block->eager][block->size_class];
			heap->free_lists[block->eager][block->size_class] = heap_block_cell(block, index);
		}

		/* Counts what stays. */
		heap->live_bytes += (size_t)block->used * block->cell_size;
		heap->live_cells += block->used;
		link = &block->next;
		if (!block->clean)
			heap_dirty_block(heap, block);
	}

	/* A freed block must leave the address set.  The set held more blocks than are left, so it never asks for memory here. */
	if (freed_block) {
		error = heap_rebuild_block_set(heap);
		if (error != 0) {
			fprintf(stderr, "browser: gc: out of memory for the block set after a sweep (%lu bytes)\n",
			    (unsigned long)(heap->block_set_capacity * 2U * sizeof(*heap->block_set)));
			abort();
		}
	}

	/* What was left for later, against what is left of it at the next collection. */
	wb_stats_add(WB_STAT_JS_GC_SWEEP_DEFERRED_BLOCKS, (int64_t)deferred_blocks);
	wb_stats_add(WB_STAT_JS_GC_SWEEP_DEFERRED_BYTES, (int64_t)deferred_bytes);
}

/* Finalizes the dead cells of a lazy or a young block (in use and not marked) and forgets them. */
static void
heap_finalize_dead(
	struct vm_heap *heap,
	struct vm_block *block)
{
	struct vm_cell *cell;
	uint32_t dead;
	uint32_t index;
	uint32_t at;
	uint64_t used;
	unsigned bit;

	/* A byte of the bitmaps at a time: most hold no dead cell, and eight of them with no cell in use are passed at once. */
	for (at = 0; at < (block->cell_count + 7U) / 8U; at++) {
		if (at % 8U == 0U) {
			used = heap_word(block->allocated, at);
			if (used == 0U) {
				at += 7U;
				continue;
			}
		}
		dead = (uint32_t)block->allocated[at] & ~(uint32_t)block->marked[at] & 0xFFU;
		if (dead == 0U)
			continue;

		/* No cell of a block without finalizers is looked at. */
		if (!block->finalizes) {
			block->allocated[at] = (uint8_t)(block->allocated[at] & ~dead);
			continue;
		}
		for (bit = 0; bit < 8U; bit++) {
			if ((dead & (1U << bit)) == 0U)
				continue;

			/* Lets the cell's type free what it owns. */
			index = at * 8U + bit;
			cell = (struct vm_cell *)heap_block_cell(block, index);
			if (cell->type != NULL && cell->type->finalize != NULL)
				cell->type->finalize(heap, cell);
		}
		block->allocated[at] = (uint8_t)(block->allocated[at] & ~dead);
	}
	block->dead = 0;
}

/* Chains the free cells of a swept block onto its class's list, the lowest address first. */
static void
heap_chain_free(
	struct vm_heap *heap,
	struct vm_block *block)
{
	uint32_t index;
	int in_use;

	/* Pushes each free cell, the highest first. */
	index = block->cell_count;
	while (index > 0) {
		index--;
		in_use = heap_bit(block->allocated, index);
		if (in_use)
			continue;
		*(void **)heap_block_cell(block, index) = heap->free_lists[0][block->size_class];
		heap->free_lists[0][block->size_class] = heap_block_cell(block, index);
	}
}

/*
 * Sweeps the first unswept block of a size class for an allocation: its dead
 * cells are finalized and its free cells are on the list, even when it has no
 * live cell (the allocation needs a block anyway).
 */
static void
heap_sweep_unswept(
	struct vm_heap *heap,
	struct vm_block *block)
{
	int64_t started;
	int64_t elapsed;

	/* Leaves the class's unswept list. */
	started = wb_stats_now_us();
	heap->unswept[block->size_class] = block->unswept_next;
	block->unswept_next = NULL;
	heap->unswept_blocks--;

	/* Finalizes, and gives the cells. */
	heap_finalize_dead(heap, block);
	block->state = VM_BLOCK_SWEPT;
	heap_chain_free(heap, block);
	elapsed = wb_stats_now_us() - started;
	heap->sweep_us += elapsed;
	wb_stats_add(WB_STAT_JS_GC_SWEEP_LAZY_US, elapsed);
}

/* Frees the blocks that a sweep found empty, and takes them out of the address set. */
static void
heap_release_empty(
	struct vm_heap *heap)
{
	struct vm_block **link;
	struct vm_block *block;
	int error;

	/* Walks the blocks, unlinking each empty one; the chain of those with a dirty card is made anew. */
	heap->dirty_blocks = NULL;
	link = &heap->blocks;
	while (*link != NULL) {
		block = *link;
		if (block->state != VM_BLOCK_EMPTY) {
			link = &block->next;
			if (!block->clean)
				heap_dirty_block(heap, block);
			continue;
		}
		*link = block->next;
		heap->block_count--;
		heap_free_pins(block);
		wb_os_aligned_free(block);
		wb_stats_memory_add(WB_MEMORY_JS, -(int64_t)VM_BLOCK_SIZE);
	}

	/* The set must forget them.  It held more blocks than are left, so it never asks for memory here. */
	error = heap_rebuild_block_set(heap);
	if (error != 0) {
		fprintf(stderr, "browser: gc: out of memory for the block set after the empty blocks went (%lu bytes)\n",
		    (unsigned long)(heap->block_set_capacity * 2U * sizeof(*heap->block_set)));
		abort();
	}
}

/*
 * Sweeps the unswept blocks, all of them (budget_us 0) or until the budget
 * is spent, and frees the ones with no live cell.  Returns how many are left.
 *
 * The whole sweep runs at the start of a collection, which counts what was
 * left of the last one's work.
 */
size_t
heap_sweep_pending(
	struct vm_heap *heap,
	uint64_t budget_us)
{
	struct vm_block *block;
	uint64_t started;
	int64_t began;
	size_t left_bytes;
	size_t left_blocks;
	unsigned size_class;
	int freed;

	/* Nothing waits. */
	if (heap->unswept_blocks == 0)
		return 0;

	/* What a collection finds left, counted before it is done. */
	started = wb_os_monotonic_ns();
	began = wb_stats_now_us();
	if (budget_us == 0) {
		left_blocks = 0;
		left_bytes = 0;
		for (size_class = 0; size_class < VM_SIZE_CLASSES; size_class++) {
			for (block = heap->unswept[size_class]; block != NULL; block = block->unswept_next) {
				left_blocks++;
				left_bytes += (size_t)block->dead * block->cell_size;
			}
		}
		wb_stats_add(WB_STAT_JS_GC_SWEEP_LEFT_BLOCKS, (int64_t)left_blocks);
		wb_stats_add(WB_STAT_JS_GC_SWEEP_LEFT_BYTES, (int64_t)left_bytes);
	}

	/* Sweeps class by class. */
	freed = 0;
	for (size_class = 0; size_class < VM_SIZE_CLASSES; size_class++) {
		while ((block = heap->unswept[size_class]) != NULL) {
			/* The budget ends the sweep between two blocks. */
			if (budget_us != 0 && (wb_os_monotonic_ns() - started) / 1000U >= budget_us)
				goto done;
			heap->unswept[size_class] = block->unswept_next;
			block->unswept_next = NULL;
			heap->unswept_blocks--;
			heap_finalize_dead(heap, block);

			/* An empty block goes back to the system; the others give their free cells. */
			if (block->used == 0U) {
				block->state = VM_BLOCK_EMPTY;
				freed = 1;
				continue;
			}
			block->state = VM_BLOCK_SWEPT;
			heap_chain_free(heap, block);
		}
	}

done:
	if (freed)
		heap_release_empty(heap);
	if (budget_us != 0)
		wb_stats_add(WB_STAT_JS_GC_SWEEP_LAZY_US, wb_stats_now_us() - began);
	return heap->unswept_blocks;
}

/*
 * Finalizes the dead cells of the blocks the last collection left for later,
 * for about budget_us microseconds, while the program has nothing else to do,
 * after the work of the code region that waits for a time (vm_jit_idle).
 * Returns how many blocks are still waiting.  A heap that is collecting or
 * lent is left alone.
 */
size_t
vm_heap_idle_sweep(
	struct vm_heap *heap,
	uint64_t budget_us)
{
	size_t left;

	/* Only the thread that owns the heap sweeps it, between collections. */
	if (heap->collecting || heap->lent != 0U || heap_borrower)
		return heap->unswept_blocks;

	/* The code region's work that waits for a time (its seals, flushes and blocks). */
	vm_jit_idle(heap);

	/* At least a microsecond. */
	if (budget_us == 0)
		budget_us = 1;

	/* A budget of time, the blocks one by one. */
	left = heap_sweep_pending(heap, budget_us);
	return left;
}

/*
 * Collects while the heap's thread waits, when the bytes allocated since the
 * last collection have passed three quarters of the threshold: the
 * collection that would soon start in an allocation does not fall on the
 * next input then.  It does so earlier when the collection may start the
 * young cells: with them the next one is far off.  wait_us is how long the thread may wait (negative: no
 * bound); a collection is run only when the last one took less, so that it
 * does not hold up the next timer.  Reports whether it collected.  Only the
 * thread that owns the heap calls it, between its rounds of work; a heap
 * that is lent, or collects at every allocation, is left alone.  The
 * collection is counted apart (js.gc.idle.*).
 */
int
vm_heap_idle_collect(
	struct vm_heap *heap,
	int64_t wait_us)
{
	size_t due;

	/* Only the thread that owns the heap collects it, between collections. */
	if (heap->collecting || heap->lent != 0U || heap_borrower)
		return 0;

	/* Due at three quarters of the threshold, and at a small part of it when the young cells may start after it. */
	due = heap->collect_at - heap->collect_at / 4U;
	if (heap->young_off && heap->young_from != 0U && heap->live_bytes >= heap->young_from && wb_stats_now_us() >= heap->young_retry)
		due = heap->collect_at / 32U;

	/* Not due soon, or not in the time there is. */
	if (heap->collect_at == 0U || heap->allocated_since < due)
		return 0;
	if (wait_us >= 0 && heap->last_collect_us >= wait_us)
		return 0;

	/* The collection. */
	heap->idle_collect = 1;
	vm_heap_collect(heap);
	heap->idle_collect = 0;
	return 1;
}

/* Sweeps the large cells: finalizes and frees the unmarked ones and closes the gaps. */
static void
heap_sweep_large(
	struct vm_heap *heap)
{
	struct vm_large *large;
	struct vm_cell *cell;
	size_t kept;
	size_t index;

	/* Keeps the marked cells in order and frees the others; the chain of those with a dirty card is made anew. */
	kept = 0;
	heap->dirty_large = NULL;
	for (index = 0; index < heap->large_count; index++) {
		large = heap->large[index];

		/* A marked cell stays in the list. */
		if (large->marked) {
			heap->large[kept] = large;
			kept++;
			if (large->card == VM_HEAP_CARD_DIRTY) {
				large->dirty_next = heap->dirty_large;
				heap->dirty_large = large;
			}
			heap->live_bytes += large->size;
			heap->live_cells++;
			continue;
		}

		/* A dead cell is finalized and freed. */
		cell = heap_large_cell(large);
		if (cell->type != NULL && cell->type->finalize != NULL)
			cell->type->finalize(heap, cell);
		wb_stats_memory_add(WB_MEMORY_JS, -(int64_t)(HEAP_LARGE_HEADER + large->size));
		wb_os_aligned_free(large);
		heap->freed_cells++;
	}

	/* Publishes the shorter list. */
	heap->large_count = kept;
}

/* Tells the unit's hook how long the running unit ran (a phase's is not counted as a task of its own). */
static void
heap_unit_noted(
	struct vm_agent *agent)
{
	uint64_t now;
	int64_t length;

	/* The length, in microseconds. */
	now = wb_os_monotonic_ns();
	length = 0;
	if (now > agent->unit_started_ns)
		length = (int64_t)((now - agent->unit_started_ns) / 1000U);

	/* The hook counts it. */
	agent->unit_hook(agent->unit_context, length, agent->unit_weak == 0U);
}

/*
 * Reports a reference the collector found to a cell it must not reach (the
 * old place of a moved cell, a moved cell given by value), with the cell or
 * the tracer that holds it, and aborts.
 */
static void
heap_report_stale(
	const struct vm_heap *heap,
	const struct vm_cell *cell,
	const char *what)
{
	const char *owner;
	const char *was;
	const char *dead;
	uintptr_t type;

	/* The holder: the cell being traced, else a tracer (by its address), else a root slot. */
	owner = "a root slot or a stack word";
	if (heap->tracing_tracer != NULL)
		owner = "a tracer";
	else if (heap->tracing != NULL && heap->tracing->type != NULL)
		owner = heap->tracing->type->name;
	was = "";
	dead = "";
	if (cell->type == &heap_moved_type && ((const struct heap_moved *)cell)->was != NULL) {
		type = (uintptr_t)((const struct heap_moved *)cell)->was;
		if ((type & HEAP_WAS_DEAD) != 0U)
			dead = ", dead";
		was = ((const struct vm_cell_type *)(type & ~HEAP_WAS_DEAD))->name;
	}
	fprintf(stderr, "browser: gc: %s %p (%s%s), held by %s (tracer %p, cell %p)\n", what, (const void *)cell, was, dead, owner,
	    (void *)(uintptr_t)heap->tracing_tracer, (const void *)heap->tracing);
	abort();
}

/*
 * Tells whether a realm has room for one more nested native step when used
 * bytes of the C stack are past the heap's budget, or the heap has none now.
 * Returns what vm_stack_check does.
 */
static PORTABLE_NOINLINE int
heap_stack_look(
	struct vm_realm *realm,
	size_t used)
{
	size_t budget;
	int is_short;

	/* The budget for the address space. */
	budget = HEAP_STACK_BUDGET_64;
	if (sizeof(void *) < 8U)
		budget = HEAP_STACK_BUDGET_32;

	/* It is the heap's as long as the pins of the running functions have room. */
	is_short = heap_pins_short(realm->heap);
	if (!is_short)
		realm->heap->stack_budget = budget;

	/* A realm with its headroom has more of the stack, and goes on without the room for pins: only built-ins run. */
	if (realm->headroom) {
		is_short = 0;
		budget += HEAP_STACK_RESERVE_64;
		if (sizeof(void *) < 8U)
			budget = HEAP_STACK_BUDGET_32 + HEAP_STACK_RESERVE_32;
	}

	/* Room for one more step. */
	if (used <= budget && !is_short)
		return 0;

	/* Past it: a stack overflow for the script. */
	return vm_throw_range_error(realm, "Maximum call stack size exceeded");
}

/*
 * Clears the pins of every old block, before a collection that may move old
 * cells marks: a block has none until the first one.  Reports ENOMEM when
 * there is no memory for them (the collection then moves nothing).
 */
static int
heap_clear_pins(
	struct vm_heap *heap)
{
	struct vm_block *block;
	int error;

	/* The pins of the last such collection are stale. */
	for (block = heap->blocks; block != NULL; block = block->next) {
		if (block->pinned != NULL) {
			memset(block->pinned, 0, VM_BLOCK_CELLS_MAX / 8U);
			continue;
		}
		error = heap_alloc_pins(block);
		if (error != 0)
			return error;
	}

	/* Succeeded: every block has its pins, all clear. */
	return 0;
}

/* Gives an old block its pins, all clear. */
static int
heap_alloc_pins(
	struct vm_block *block)
{
	/* The bits, one for each cell. */
	block->pinned = calloc(1, VM_BLOCK_CELLS_MAX / 8U);
	if (block->pinned == NULL)
		return ENOMEM;
	wb_stats_memory_add(WB_MEMORY_JS, (int64_t)(VM_BLOCK_CELLS_MAX / 8U));

	/* Succeeded: the block has its pins. */
	return 0;
}

/* Frees the pins of an old block, when it was given any. */
static void
heap_free_pins(
	struct vm_block *block)
{
	/* Only a collection that moves old cells gives them. */
	if (block->pinned == NULL)
		return;
	free(block->pinned);
	block->pinned = NULL;
	wb_stats_memory_add(WB_MEMORY_JS, -(int64_t)(VM_BLOCK_CELLS_MAX / 8U));
}

/*
 * Tells whether a cell may move: not a cell of a type made old (which C
 * structures keep by address), not an atom (the atom table and the shapes
 * keep it) nor a string made to stay, not a place a collection moved from.
 */
static int
heap_movable(
	const struct vm_heap *heap,
	const struct vm_cell *cell)
{
	const struct vm_cell_type *type;

	UNUSED_PARAMETER(heap);

	/* A cell without a type, a type made old, a forwarded or poisoned place. */
	type = cell->type;
	if (type == NULL || (type->flags & VM_CELL_PRETENURE) != 0U)
		return 0;
	if (type == &vm_forwarded_type || type == &heap_moved_type)
		return 0;

	/* An atom, or a string made to stay. */
	if (type == &vm_string_type && (((const struct vm_string *)cell)->flags & (VM_STRING_ATOM | VM_STRING_FIXED)) != 0U)
		return 0;

#if VM_GC_TEST_STACK
	/* A cell C code keeps by its address, in the test of moving. */
	if (heap->move_stress && (type->flags & VM_CELL_FIXED) != 0U)
		return 0;
#endif

	/* Any other cell. */
	return 1;
}

/*
 * Takes a free cell of a size class and kind during a collection, for a cell
 * it moves: marked (it is live) and pinned (it is not moved again), and
 * counted in its block.  Returns NULL when no block can be had.
 */
static struct vm_cell *
heap_take_cell(
	struct vm_heap *heap,
	unsigned size_class,
	unsigned eager)
{
	struct vm_block *block;
	struct vm_cell *cell;
	void **free_list;
	uint32_t index;

	/* A free cell of the class and kind, from an unswept block or a new one if none is left. */
	free_list = &heap->free_lists[eager][size_class];
	while (*free_list == NULL) {
		block = NULL;
		if (!eager)
			block = heap->unswept[size_class];
		if (block != NULL) {
			heap_sweep_unswept(heap, block);
			continue;
		}
		if (heap_add_block(heap, size_class, eager) != 0)
			return NULL;
	}

	/* Unlinks it and counts it as a live cell of its block. */
	cell = *free_list;
	*free_list = *(void **)cell;
	block = heap_block_of(heap, (uintptr_t)cell);
	index = vm_block_cell_index(block, (uint32_t)((unsigned char *)cell - (unsigned char *)block - block->first_offset));
	heap_set_bit(block->allocated, index);
	heap_set_bit(block->marked, index);
	if (block->pinned != NULL)
		heap_set_bit(block->pinned, index);
	block->used++;
	block->live++;

	/* Succeeded: the cell, whose bytes the caller writes. */
	return cell;
}

/*
 * Moves each marked cell that is not pinned and may move (the test of
 * moving): copies it to another free cell of its size class and kind and
 * forwards the old place to it, which is no longer marked.  The blocks
 * added for the copies come before the first block and are not walked.
 */
static void
heap_move_marked(
	struct vm_heap *heap)
{
	struct vm_forwarded *forwarded;
	struct vm_block *block;
	struct vm_cell *cell;
	struct vm_cell *to;
	uint32_t index;
	uint32_t at;
	unsigned movable;
	unsigned bit;
	int error;

	/* Each block there was before the first copy. */
	for (block = heap->blocks; block != NULL; block = block->next) {
		for (at = 0; at < (block->cell_count + 7U) / 8U; at++) {
			movable = (unsigned)block->allocated[at] & (unsigned)block->marked[at] & ~(unsigned)block->pinned[at] & 0xFFU;
			for (bit = 0; movable != 0U && bit < 8U; bit++) {
				if ((movable & (1U << bit)) == 0U)
					continue;
				index = at * 8U + bit;
				cell = (struct vm_cell *)heap_block_cell(block, index);
				if (!heap_movable(heap, cell))
					continue;

				/* The copy; without room the cell stays. */
				to = heap_take_cell(heap, block->size_class, block->eager);
				if (to == NULL)
					continue;
				memcpy(to, cell, block->cell_size);
				/* The copy's card is dirty: it may hold young cells, as the cell did. */
				vm_heap_barrier_sized(heap, to);

				/* The old place forwards to it and is no longer a live cell. */
				forwarded = (struct vm_forwarded *)cell;
				forwarded->cell.type = &vm_forwarded_type;
				forwarded->to = to;
				heap_clear_bit(block->marked, index);
				block->live--;

				/* Only the test of moving comes here: the program ends when the list has no memory. */
				error = wb_vector_push(&heap->moved, &cell);
				if (error != 0) {
					fprintf(stderr, "browser: gc: out of memory for the list of moved cells (%lu and more items of %lu bytes)\n",
					    (unsigned long)heap->moved.count + 1U, (unsigned long)heap->moved.item_size);
					abort();
				}
				heap->moved_cells++;
			}
		}
	}
}

/* Fixes the slots of the roots, the microtasks and the tracers (the slots of the atoms and the kept code refer to cells that never move). */
static void
heap_fix_roots(
	struct vm_heap *heap)
{
	struct vm_tracer_entry *entries;
	struct vm_cell ***slots;
	size_t index;

	/* The root slots. */
	slots = heap->roots.items;
	for (index = 0; index < heap->roots.count; index++)
		vm_heap_visit(heap, slots[index]);

	/* The slots C code keeps its values in. */
	heap_pins_visit(heap);

	/* The agent's microtasks and the realms with rejections waiting. */
	vm_jobs_trace(heap);

	/* Each subsystem's cells. */
	entries = heap->tracers.items;
	for (index = 0; index < heap->tracers.count; index++) {
		heap->tracing_tracer = entries[index].tracer;
		entries[index].tracer(heap, entries[index].context);
	}
	heap->tracing_tracer = NULL;
}

/*
 * Traces every marked cell again: to fix the slots of the live cells (the
 * copies too) when some moved, or to find the weak ones when their list had no
 * memory.  Reports whether that marked a cell that was to be traced.
 *
 * What a minor collection marks is young: the old cells, whose marks are the
 * last major collection's, count only as its roots.  A tracer may hand over a
 * weak cell that nothing marked, so a walk for those begins with the roots.
 */
static int
heap_trace_live(
	struct vm_heap *heap)
{
	struct vm_block *block;
	size_t item;
	int marked;
	int more;

	/* The roots, for the weak cells. */
	if (heap->weak_walk != HEAP_WEAK_LIST) {
		if (heap->minor) {
			heap_minor_roots(heap, 0);
		} else {
			heap_mark_root_set(heap);
		}
	}
	marked = heap_trace_queued(heap) != 0;

	/* The small cells: the old blocks', then the young ones' (a cell that stayed young may hold a moved cell). */
	block = heap->blocks;
	if (heap->minor)
		block = NULL;
	item = 0;
	for (;;) {
		if (block == NULL) {
			while (item < heap->pool_count && heap_pool_block(heap, (uint32_t)item)->role != VM_ROLE_YOUNG)
				item++;
			if (item == heap->pool_count)
				break;
			block = heap_pool_block(heap, (uint32_t)item);
			item++;
		}
		more = heap_trace_block(heap, block);
		if (more)
			marked = 1;
		block = block->role == VM_ROLE_OLD ? block->next : NULL;
	}

	/* The large cells. */
	for (item = 0; !heap->minor && item < heap->large_count; item++) {
		if (!heap->large[item]->marked)
			continue;
		more = heap_trace_again(heap, heap_large_cell(heap->large[item]));
		if (more)
			marked = 1;
	}

	/* The cells the mark stack had no room for. */
	more = heap_trace_lost(heap);
	if (more)
		marked = 1;
	return marked;
}

/* Traces every marked cell of a block again; reports whether that marked a cell that was to be traced. */
static int
heap_trace_block(
	struct vm_heap *heap,
	struct vm_block *block)
{
	uint32_t index;
	uint32_t at;
	unsigned live;
	unsigned bit;
	int marked;
	int more;

	/* The cells whose bits are set, those marked meanwhile too (which does no harm). */
	marked = 0;
	for (at = 0; at < (block->cell_count + 7U) / 8U; at++) {
		live = (unsigned)block->allocated[at] & (unsigned)block->marked[at] & 0xFFU;
		for (bit = 0; live != 0U && bit < 8U; bit++) {
			if ((live & (1U << bit)) == 0U)
				continue;
			index = at * 8U + bit;
			more = heap_trace_again(heap, (struct vm_cell *)heap_block_cell(block, index));
			if (more)
				marked = 1;
		}
	}
	return marked;
}

/*
 * Traces a marked cell and what that marks.  Reports whether a cell was
 * marked that was to be traced.
 *
 * While the weak cells are visited without an index, that is done until it
 * marks no more: a table whose values lead to its other keys has more to mark
 * each time, and would take a walk over the heap for each of them otherwise.
 */
static int
heap_trace_again(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	size_t traced;
	int marked;

	/* The cell itself is the one that is always traced. */
	marked = 0;
	for (;;) {
		heap_queue_cell(heap, cell);
		traced = heap_trace_queued(heap);
		if (traced <= 1U)
			break;
		marked = 1;
		if (heap->weak_walk != HEAP_WEAK_VISIT || heap->ephemeron_indexing)
			break;
	}
	return marked;
}

/*
 * Poisons the old places of the cells the test of moving moved, once every
 * slot is fixed: each becomes a cell of its own type with its bytes filled,
 * kept marked so that this collection does not free it and the next one
 * does (a precise reference that reaches it then aborts).
 */
static void
heap_poison_moved(
	struct vm_heap *heap)
{
	const struct vm_cell_type *type;
	struct vm_cell **cells;
	struct vm_block *block;
	struct vm_cell *cell;
	uint32_t index;
	size_t item;

	/* Each old place, which keeps the moved cell's type for the report of a stale reference. */
	cells = heap->moved.items;
	for (item = 0; item < heap->moved.count; item++) {
		cell = cells[item];
		block = heap_block_of(heap, (uintptr_t)cell);
		index = vm_block_cell_index(block, (uint32_t)((unsigned char *)cell - (unsigned char *)block - block->first_offset));
		type = ((struct vm_forwarded *)cell)->to->type;
		memset((unsigned char *)cell + sizeof(*cell), HEAP_POISON, block->cell_size - sizeof(*cell));
		((struct heap_moved *)cell)->was = type;
		cell->type = &heap_moved_type;
		heap_set_bit(block->marked, index);
		block->live++;
	}
	wb_vector_clear(&heap->moved);
}

/*
 * Poisons the dead cells of the old blocks and the large ones (the test of
 * moving, VM_GC_MOVE_DEAD=n), before the sweep: each is finalized now, whatever
 * its kind, and its place is kept marked, so that the sweep leaves it.  Every
 * nth collection leaves the places poisoned by the ones before it to its
 * sweep, so a place is out of use for one to n collections.
 */
static void
heap_poison_dead(
	struct vm_heap *heap)
{
	struct vm_block *block;
	struct vm_cell *cell;
	uint32_t index;
	size_t item;
	int release;
	int in_use;
	int marked;

	/* Whether the places poisoned earlier go to the sweep. */
	release = heap->collections % heap->move_dead == 0U;

	/* The small cells in use and not marked. */
	for (block = heap->blocks; block != NULL; block = block->next) {
		for (index = 0; index < block->cell_count; index++) {
			/* A free place, and a live cell. */
			in_use = heap_bit(block->allocated, index);
			if (!in_use)
				continue;
			marked = heap_bit(block->marked, index);
			if (marked)
				continue;

			/* A cell that died now is poisoned; a place poisoned earlier may go. */
			cell = (struct vm_cell *)heap_block_cell(block, index);
			if (cell->type != &heap_moved_type) {
				heap_poison_cell(heap, cell, block->cell_size);
			} else if (release) {
				continue;
			}

			/* The mark keeps the place from the sweep. */
			heap_set_bit(block->marked, index);
			block->live++;
		}
	}

	/* The large cells not marked. */
	for (item = 0; item < heap->large_count; item++) {
		if (heap->large[item]->marked)
			continue;

		/* The same as for a small one. */
		cell = heap_large_cell(heap->large[item]);
		if (cell->type != &heap_moved_type) {
			heap_poison_cell(heap, cell, heap->large[item]->size);
		} else if (release) {
			continue;
		}
		heap->large[item]->marked = 1;
	}
}

/* Finalizes a dead cell and fills its place, which keeps the cell's type for the report of a stale reference. */
static void
heap_poison_cell(
	struct vm_heap *heap,
	struct vm_cell *cell,
	size_t size)
{
	const struct vm_cell_type *type;
	struct heap_moved *place;

	/* Lets the cell's type free what it owns. */
	type = cell->type;
	if (type != NULL && type->finalize != NULL)
		type->finalize(heap, cell);

	/* The place, as one a cell moved from but for the byte. */
	place = (struct heap_moved *)cell;
	memset(cell, HEAP_POISON_DEAD, size);
	cell->type = &heap_moved_type;

	/* What was there, with the mark that it died; a cell not made yet had no type. */
	place->was = NULL;
	if (type != NULL)
		place->was = (const struct vm_cell_type *)((uintptr_t)type | HEAP_WAS_DEAD);
}

#if HEAP_FAKE_FRAMES
/*
 * Has the address sanitizer stop the program where it touches a poisoned
 * place (on, at the end of a collection), or lets the collector read them
 * (off, at its start and at the heap's end).
 */
static void
heap_guard_poison(
	struct vm_heap *heap,
	int on)
{
	struct vm_block *block;
	struct vm_cell *cell;
	uint32_t index;
	size_t item;
	int in_use;
	int marked;

	/* The small cells: every place of a block is let go of at once. */
	for (block = heap->blocks; block != NULL; block = block->next) {
		if (!on) {
			__asan_unpoison_memory_region(heap_block_cell(block, 0), (size_t)block->cell_count * block->cell_size);
			continue;
		}

		/* On, a poisoned place is one in use and marked, which no cell has. */
		for (index = 0; index < block->cell_count; index++) {
			in_use = heap_bit(block->allocated, index);
			if (!in_use)
				continue;
			marked = heap_bit(block->marked, index);
			if (!marked)
				continue;

			/* The place, whole. */
			cell = (struct vm_cell *)heap_block_cell(block, index);
			if (cell->type == &heap_moved_type)
				__asan_poison_memory_region(cell, block->cell_size);
		}
	}

	/* The large cells. */
	for (item = 0; item < heap->large_count; item++) {
		cell = heap_large_cell(heap->large[item]);
		if (!on) {
			__asan_unpoison_memory_region(cell, heap->large[item]->size);
		} else if (cell->type == &heap_moved_type) {
			__asan_poison_memory_region(cell, heap->large[item]->size);
		}
	}
}
#endif

#if VM_GC_TEST_STACK
/*
 * Tells whether a word of the C stack is passed over in the test of moving
 * (VM_GC_MOVE_STACK): it points into a cell of a kind the stack does not keep.
 */
static int
heap_stack_blind(
	struct vm_heap *heap,
	uintptr_t word)
{
	const struct vm_cell_type *type;
	struct vm_cell *cell;

	/* Only a collection that moves cells poisons what the stack no longer keeps. */
	if (!heap->move_stress || heap->head.gc_phase != VM_GC_PHASE_MARK)
		return 0;

	/* A word that points into no cell keeps nothing. */
	cell = vm_heap_find_cell(heap, word);
	if (cell == NULL || cell->type == NULL)
		return 0;

	/* An atom, or a string made to stay. */
	type = cell->type;
	if (type == &vm_string_type && (((const struct vm_string *)cell)->flags & (VM_STRING_ATOM | VM_STRING_FIXED)) != 0U)
		return (heap->move_blind & HEAP_BLIND_FIXED) != 0U;

	/* A string of the script's. */
	if ((type->flags & VM_CELL_TEXT) != 0U)
		return (heap->move_blind & HEAP_BLIND_STRING) != 0U;

	/* A cell that is never to move. */
	if ((type->flags & (VM_CELL_FIXED | VM_CELL_PRETENURE)) != 0U)
		return (heap->move_blind & HEAP_BLIND_FIXED) != 0U;

	/* Any other cell is the script's. */
	return (heap->move_blind & HEAP_BLIND_SCRIPT) != 0U;
}

/*
 * Tells whether an allocation may collect, for the programs of the test of
 * moving, and checks what it may not do: collect in a stretch of code that
 * said nothing would, or take a cell that is never to move on a thread that
 * has no turn at the heap.
 *
 * It may not when the cell is never to move, by its type or because it is
 * made to stay (vm_heap_alloc_old): that is asked of a heap that moves its
 * cells, and of one in such a stretch.  There an allocation of such a cell
 * past the heap's limit fails at once, where it would collect first and try
 * again without the test.
 */
static int
heap_test_alloc(
	struct vm_heap *heap,
	const struct vm_cell_type *type)
{
	int fixed;

	/* Whether the cell is never to move. */
	fixed = 0;
	if (heap->test_making_fixed != 0U) {
		/* It is made to stay. */
		fixed = 1;
	} else if (type != NULL && (type->flags & (VM_CELL_FIXED | VM_CELL_PRETENURE)) != 0U) {
		/* Its type says so. */
		fixed = 1;
	}

	/* Any other allocation is a place where the heap may collect. */
	if (!fixed) {
		heap_test_point(heap);
		return 1;
	}

	/* The lists the cell is taken from have no lock. */
	heap_test_thread(heap);

	/* No collection comes with it. */
	if (heap->move_stress || heap->no_gc != 0U)
		return 0;

	/* Without the test the heap collects at any allocation. */
	return 1;
}

/* Ends the program at a place where the heap may collect, whether it is about to or not, in a stretch of code that must not collect. */
static void
heap_test_point(
	const struct vm_heap *heap)
{
	/* The running code is in no such stretch. */
	if (heap->no_gc == 0U)
		return;

	/* A pointer no slot has may be in use. */
	fprintf(stderr, "browser: gc: a place that may collect between vm_no_gc_begin and vm_no_gc_end\n");
	abort();
}

/*
 * Notes the thread the heap's tasks run on from now on, by the base of its
 * stack.  A base the heap had before is put back by the thread that ran the
 * tasks meanwhile (vm_heap_stack_base), not by its own: the tasks are again
 * its own thread's, and the threads that came after it are forgotten.  A new
 * base is of the calling thread.
 */
static void
heap_test_stack(
	struct vm_heap *heap,
	const void *base)
{
	unsigned index;

	/* One put back, the one set last first. */
	for (index = heap->test_stack_count; index > 0U; index--) {
		if (heap->test_stacks[index - 1U].base == base) {
			heap->test_stack_count = index;
			return;
		}
	}

	/* A new one, over those that wait. */
	if (heap->test_stack_count == VM_TEST_STACKS) {
		fprintf(stderr, "browser: gc: more than %u stack bases are to be put back\n", VM_TEST_STACKS);
		abort();
	}
	heap->test_stacks[heap->test_stack_count].base = base;
	heap->test_stacks[heap->test_stack_count].thread = &heap_borrower;
	heap->test_stack_count++;
}

/*
 * Ends the program when a thread takes a cell that is never to move without
 * a turn at the heap.  The heap's own thread has it; so has one the heap is
 * lent to; and while several make strings in the heap, only the one whose
 * turn it is (vm_heap_share_strings).
 */
static void
heap_test_thread(
	const struct vm_heap *heap)
{
	int turn;

	/* Whether the calling thread has the turn. */
	turn = 0;
	if (heap->strings_held != NULL) {
		/* Several threads share the heap. */
		turn = heap->strings_held();
	} else if (heap->test_stack_count == 0U || heap->test_stacks[heap->test_stack_count - 1U].thread == &heap_borrower) {
		/* The heap's own thread, or a heap nobody named one for. */
		turn = 1;
	} else if (heap->lent != 0U && heap_borrower) {
		/* A thread the heap is lent to. */
		turn = 1;
	}
	if (turn)
		return;

	/* Two threads may be changing the same lists. */
	fprintf(stderr, "browser: gc: a cell that is never to move is made on a thread without a turn at the heap\n");
	abort();
}

/*
 * Ends the program when the environment names a part of the test of moving
 * (heap_parse_move) without the test (VM_GC_MOVE): it would pass for having
 * tested nothing.
 */
static void
heap_refuse_move(void)
{
	static const char *const names[] = { "VM_GC_MOVE_DEAD", "VM_GC_MOVE_STACK", "VM_GC_MOVE_FIRST", "VM_GC_MOVE_EVERY" };
	size_t index;
	size_t count;
	int given;

	/* Each part; one that is given as 0 asks for nothing. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		given = heap_parse_count(names[index], &count);
		if (given && count != 0U) {
			fprintf(stderr, "browser: %s does nothing without VM_GC_MOVE\n", names[index]);
			abort();
		}
	}
}
#endif

/*
 * Reads what else the test of moving does from the environment: for how many
 * collections the dead cells' places are kept poisoned (VM_GC_MOVE_DEAD, 0 for
 * none), what the stack's words do not keep (VM_GC_MOVE_STACK, a sum of
 * HEAP_BLIND_*, which poisons the dead cells too), and after how many bytes
 * the first collection comes (VM_GC_MOVE_FIRST), which shifts every later one.
 * VM_GC_MOVE_STACK is read only where VM_GC_TEST_STACK builds it in.
 */
static void
heap_parse_move(
	struct vm_heap *heap)
{
	size_t count;
	int given;

	/* The dead cells. */
	given = heap_parse_count("VM_GC_MOVE_DEAD", &count);
	if (given)
		heap->move_dead = count;

#if VM_GC_TEST_STACK
	/* The test itself is asked for with a number, as its parts are. */
	(void)heap_parse_count("VM_GC_MOVE", &count);

	/* The stack; without the poison a cell it no longer keeps would be used again unseen. */
	given = heap_parse_count("VM_GC_MOVE_STACK", &count);
	if (given && count > HEAP_BLIND_ALL) {
		fprintf(stderr, "browser: VM_GC_MOVE_STACK is more than %u\n", HEAP_BLIND_ALL);
		abort();
	}
	if (given)
		heap->move_blind = (unsigned)count;
	if (heap->move_blind != 0U && heap->move_dead == 0U)
		heap->move_dead = 1U;
#endif

	/* The first collection. */
	given = heap_parse_count("VM_GC_MOVE_FIRST", &count);
	if (given && count != 0U)
		heap_collect_at(heap, count);
}

/*
 * Reads a count from the environment; reports 0 when the name is not there,
 * or is empty.  A text that is no number ends the program: a test that was
 * asked for would not run, and nothing would tell.
 */
static int
heap_parse_count(
	const char *name,
	size_t *count)
{
	const char *text;
	char *end;

	/* Nothing asked for. */
	text = getenv(name);
	if (text == NULL || text[0] == '\0')
		return 0;

	/* Digits only, to the end. */
	*count = (size_t)strtoul(text, &end, 10);
	if (text[0] < '0' || text[0] > '9' || *end != '\0') {
		fprintf(stderr, "browser: %s is not a number: %s\n", name, text);
		abort();
	}

	/* The count is the caller's. */
	return 1;
}

/*
 * Dirties the card of a cell just made outside the young cells while the
 * heap has some (the owner range is not empty): a store into a new cell
 * takes no barrier until the next allocation, whichever generation the
 * cell is in.
 */
static void
heap_card_dirty_new(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	/* Without young cells no card is looked at. */
	if (heap->head.owner_size == 0U)
		return;

	/* A young cell needs no card. */
	if ((uintptr_t)cell - heap->head.owner_base < heap->head.owner_size)
		return;

	/* The cell's card, as the barrier would dirty it. */
	vm_heap_barrier_sized(heap, cell);
}

/*
 * Checks the write barrier at the start of a collection (vm_heap_set_verify):
 * reads the slots of the cells the last collection left alive, unless the
 * cards are not trusted yet, then cleans every card.
 */
static void
heap_verify(
	struct vm_heap *heap)
{
	struct vm_block *block;
	struct vm_large *large;
	struct vm_cell *cell;
	uint32_t index;
	size_t item;
	int in_use;
	int marked;
	int skips;

	/* The first collection only starts the cards. */
	if (!heap->verify_armed)
		goto clean;

	/* Reads the slots of each small cell the last collection marked (its marks are still there). */
	for (block = heap->blocks; block != NULL; block = block->next) {
		for (index = 0; index < block->cell_count; index++) {
			/* A free cell, a new cell and a dead one are no owners to check. */
			in_use = heap_bit(block->allocated, index);
			if (!in_use)
				continue;
			marked = heap_bit(block->marked, index);
			if (!marked)
				continue;

			/* A cell traced whole needs no card; a cell without a trace has no slots. */
			cell = (struct vm_cell *)heap_block_cell(block, index);
			if (cell->type == NULL || cell->type->trace == NULL)
				continue;
			skips = heap_verify_skips(heap, cell);
			if (skips)
				continue;

			/* The cell's slots, against its card. */
			heap->verify_owner = cell;
			heap->verify_card = &block->cards[((uintptr_t)cell - (uintptr_t)block) >> VM_HEAP_CARD_SHIFT];
			cell->type->trace(heap, cell);
		}
	}

	/* The same for the large cells, against their own cards. */
	for (item = 0; item < heap->large_count; item++) {
		large = heap->large[item];
		cell = heap_large_cell(large);
		if (!large->marked || cell->type == NULL || cell->type->trace == NULL)
			continue;
		skips = heap_verify_skips(heap, cell);
		if (skips)
			continue;
		heap->verify_owner = cell;
		heap->verify_card = &large->card;
		cell->type->trace(heap, cell);
	}
	heap->verify_owner = NULL;
	heap->verify_card = NULL;

clean:
	/* The cards start clean for the stores until the next collection. */
	heap_clean_cards(heap);
	heap->verify_armed = 1;
}

/* Tells whether a cell is traced whole by every collection of the young cells (vm_heap_scan_always). */
static int
heap_verify_skips(
	const struct vm_heap *heap,
	const struct vm_cell *cell)
{
	struct vm_cell *const *cells;
	size_t index;

	/* The list is short: a realm or a document each. */
	cells = heap->always.items;
	for (index = 0; index < heap->always.count; index++) {
		if (cells[index] == cell)
			return 1;
	}

	/* Not one of them. */
	return 0;
}

/*
 * Takes a slot of the owner being checked that refers to a cell the last
 * collection did not leave alive (a new one): the owner's card must be dirty.
 */
static void
heap_verify_target(
	struct vm_heap *heap,
	const struct vm_cell *target,
	int allocated)
{
	/* A free cell is no new one (a stale slot is another fault), nor is one that is never young. */
	if (!allocated)
		return;
	if (target->type != NULL && (target->type->flags & VM_CELL_PRETENURE) != 0U)
		return;

	/* The barrier remembered the owner. */
	if (*heap->verify_card == VM_HEAP_CARD_DIRTY)
		return;

	/* A store without its barrier. */
	heap_verify_violation(heap, target, "refers to a new");
}

/* Counts a store without its barrier (the owner being checked, in a relation to a target) and names its two types: aborts, or, when the check only reports, names each pair of types once. */
static void
heap_verify_violation(
	struct vm_heap *heap,
	const struct vm_cell *target,
	const char *relation)
{
	const struct vm_cell_type *owner_type;
	const struct vm_cell_type *target_type;
	const char *target_name;
	size_t pair;

	/* Counted, with the two types. */
	heap->verify_violations++;
	owner_type = heap->verify_owner->type;
	target_type = target->type;
	target_name = "(none)";
	if (target_type != NULL)
		target_name = target_type->name;

	/* Aborts with the two types, unless the check only reports. */
	if (heap->verify == VM_GC_VERIFY_ABORT) {
		fprintf(stderr, "browser: gc verify: a %s %s %s without the write barrier\n", owner_type->name, relation, target_name);
		abort();
	}

	/* Names each pair of types once. */
	for (pair = 0; pair < heap->verify_pair_count; pair++) {
		if (heap->verify_pairs[pair][0] == owner_type && heap->verify_pairs[pair][1] == target_type)
			return;
	}
	if (heap->verify_pair_count < VM_VERIFY_PAIRS) {
		heap->verify_pairs[heap->verify_pair_count][0] = owner_type;
		heap->verify_pairs[heap->verify_pair_count][1] = target_type;
		heap->verify_pair_count++;
	}
	fprintf(stderr, "browser: gc verify: a %s %s %s without the write barrier\n", owner_type->name, relation, target_name);
}

/*
 * Checks at the start of a collection every reference the cells gained since
 * the last one (vm_heap_set_verify_edges), then cleans every card.
 *
 * Every cell is read, the new ones too: what they refer to now is what the
 * next collection compares with.
 */
static void
heap_verify_edges(
	struct vm_heap *heap)
{
	struct vm_block *block;
	struct vm_large *large;
	struct vm_cell *cell;
	uint8_t card;
	uint32_t index;
	size_t item;
	int in_use;
	int marked;

	/* The dead cells the last collection left go first: what they refer to may be gone. */
	(void)heap_sweep_pending(heap, 0);
	heap->edges_reading = 1;

	/* Each small cell, with its mark of the last collection and its card. */
	for (block = heap->blocks; block != NULL; block = block->next) {
		for (index = 0; index < block->cell_count; index++) {
			in_use = heap_bit(block->allocated, index);
			if (!in_use)
				continue;
			cell = (struct vm_cell *)heap_block_cell(block, index);
			marked = heap_bit(block->marked, index);
			card = block->cards[((uintptr_t)cell - (uintptr_t)block) >> VM_HEAP_CARD_SHIFT];
			heap_verify_edges_cell(heap, cell, marked, card);
		}
	}

	/* Each large cell, with its own. */
	for (item = 0; item < heap->large_count; item++) {
		large = heap->large[item];
		heap_verify_edges_cell(heap, heap_large_cell(large), large->marked != 0, large->card);
	}

	/* What was read is kept for the next collection, and the cards start clean for the stores until then. */
	vm_heap_edges_end(heap->edges);
	heap->edges_reading = 0;
	heap->verify_owner = NULL;
	heap_clean_cards(heap);
	heap->verify_armed = 1;
}

/* Reads the references of one cell, and reports those it gained when it was alive at the last collection (marked) and its card is clean. */
static void
heap_verify_edges_cell(
	struct vm_heap *heap,
	struct vm_cell *cell,
	int marked,
	uint8_t card)
{
	const struct vm_cell *gained[HEAP_GAINED_MAX];
	size_t count;
	size_t index;
	int skips;

	/* A cell without a trace has no slots. */
	if (cell->type == NULL || cell->type->trace == NULL)
		return;

	/* Its slots, each handed to heap_verify_edges_add. */
	heap->verify_owner = cell;
	vm_heap_edges_owner(heap->edges);
	cell->type->trace(heap, cell);
	count = vm_heap_edges_settle(heap->edges, cell, gained, HEAP_GAINED_MAX);

	/* A new cell, one whose card tells of a store and one traced whole owe nothing. */
	if (count == 0 || !marked || card == VM_HEAP_CARD_DIRTY || !heap->verify_armed)
		return;
	skips = heap_verify_skips(heap, cell);
	if (skips)
		return;

	/* Each reference gained is a store without its barrier. */
	for (index = 0; index < count; index++)
		heap_verify_violation(heap, gained[index], "came to refer to a");
}

/* Keeps a reference of the cell being read, unless a store of it needs no barrier: a cell of another heap, an atom, or the shape of a cell that is no shape. */
static void
heap_verify_edges_add(
	struct vm_heap *heap,
	struct vm_cell *target)
{
	struct vm_cell *found;
	int target_is_shape;
	int owner_is_shape;

	/* A cell this heap does not collect is no target. */
	found = vm_heap_find_cell(heap, (uintptr_t)target);
	if (found != target)
		return;

	/* The atom table keeps the atoms the program uses. */
	if (target->type == &vm_string_type && (((const struct vm_string *)target)->flags & VM_STRING_ATOM) != 0U)
		return;

	/* A shape is kept by the shapes; its own references to others are looked at. */
	target_is_shape = vm_cell_is_shape(target);
	if (target_is_shape) {
		owner_is_shape = vm_cell_is_shape(heap->verify_owner);
		if (!owner_is_shape)
			return;
	}

	/* The cell joins its owner's references. */
	vm_heap_edges_add(heap->edges, target);
}

/*
 * Cleans every card of the blocks and the large cells.
 */
void
heap_clean_cards(
	struct vm_heap *heap)
{
	struct vm_block *block;
	struct vm_large *large;

	/* The blocks with a dirty card. */
	for (block = heap->dirty_blocks; block != NULL; block = block->dirty_next) {
		memset(block->cards, VM_HEAP_CARD_CLEAN, sizeof(block->cards));
		block->clean = 1U;
	}
	heap->dirty_blocks = NULL;

	/* The large cells with one. */
	for (large = heap->dirty_large; large != NULL; large = large->dirty_next)
		large->card = VM_HEAP_CARD_CLEAN;
	heap->dirty_large = NULL;
}

/*
 * Reads VM_GC_YOUNG: "0" makes no young cells, as without it; "eden,survivor"
 * makes them in a pool of so many blocks (a page's sizes are 64,16 on a
 * machine with much memory and 32,8 on another; "1" is an Eden of one block,
 * which collects very often); "eden,survivor,MiB" makes them only from so many
 * MiB of live cells on.
 */
static void
heap_parse_young(
	struct vm_heap *heap,
	const char *text)
{
	unsigned long eden;
	unsigned long survivor;
	unsigned long from;
	char *end;

	/* The blocks of Eden; none means no young cells. */
	eden = strtoul(text, &end, 10);
	if (eden == 0UL) {
		heap->young_none = 1;
		heap->young_off = 1;
		return;
	}

	/* The blocks of each survivor space, after a comma (a quarter of Eden's, at least one, when left out). */
	survivor = eden / 4UL;
	if (*end == ',')
		survivor = strtoul(end + 1, &end, 10);
	if (survivor == 0UL)
		survivor = 1UL;
	if (eden > 4096UL)
		eden = 4096UL;
	if (survivor > 1024UL)
		survivor = 1024UL;
	heap->eden_budget = (uint32_t)eden;
	heap->survivor_budget = (uint32_t)survivor;
	heap->young_none = 0;
	heap->young_off = 0;

	/* The MiB of live cells from which the young cells start, after another comma (at once when left out). */
	from = 0UL;
	if (*end == ',')
		from = strtoul(end + 1, NULL, 10);
	if (from > (unsigned long)(SIZE_MAX >> 20))
		from = (unsigned long)(SIZE_MAX >> 20);
	if (from != 0UL) {
		heap->young_from = (size_t)from << 20;
		heap->young_off = 1;
	}
}

/*
 * Gives the barrier the pool's range, which it remembers the old cells for,
 * or an empty one while the heap makes no young cells (the barrier rests).
 */
void
heap_barrier_range(
	struct vm_heap *heap)
{
	uintptr_t size;

	/* The size alone makes a range empty: the bases are the pool's from its start on. */
	size = heap->young_size;
	if (heap->young_off)
		size = 0;
	heap->head.target_base = heap->young_base;
	heap->head.target_size = size;
	heap->head.owner_base = heap->young_base;
	heap->head.owner_size = size;
}

/*
 * Starts making young cells after a major collection, where the heap makes
 * none for now: in one that found no memory for the pool, and in one told to
 * choose when the live cells the collection left are enough for the marks of
 * the next ones to cost more than the minor collections; in both once the
 * wait the failure set is over.  While they are off there is no minor
 * collection, so the barrier rests (its ranges are empty); the cards are then
 * as the marks of this collection left them.
 */
static void
heap_young_start(
	struct vm_heap *heap)
{
	/* They are made already, never, or not in a heap this small. */
	if (!heap->young_off || heap->young_none || heap->live_bytes < heap->young_from)
		return;

	/* Nor while the wait after a failure lasts. */
	if (wb_stats_now_us() < heap->young_retry)
		return;

	wb_stats_add(WB_STAT_JS_GC_YOUNG_STARTS, 1);

	/* A new trial, with the barrier at work again (without a pool the first young cell starts it). */
	heap->young_off = 0;
	if (heap->pool_count != 0U)
		heap_barrier_range(heap);
	heap->trial_minors = 0;
	heap->trial_made = 0;
	heap->trial_promoted = 0;
	heap->trial_us = 0;
}

/* Stops the young cells until a wait is over, which is twice as long the next time. */
static void
heap_young_stop(
	struct vm_heap *heap)
{
	/* No young cells, and the time from which they may start again (heap_young_start). */
	wb_stats_add(WB_STAT_JS_GC_YOUNG_STOPS, 1);
	heap->young_off = 1;
	heap->young_retry = wb_stats_now_us() + heap->young_wait;
	heap->young_wait *= 2;
	if (heap->young_wait > HEAP_TRIAL_WAIT_MAX)
		heap->young_wait = HEAP_TRIAL_WAIT_MAX;
}

/*
 * Judges the young cells after a minor collection of made young bytes that
 * took elapsed: over a trial, the minor collections must take no longer than
 * the major ones would for the bytes they freed (the time of the last major
 * collection and of the sweeps after one, for each byte it leaves to
 * allocate until the next).  When they do,
 * the cells are made old again until the first major collection after a
 * while, twice as long as the last time.
 */
static void
heap_young_judge(
	struct vm_heap *heap,
	size_t made,
	int64_t elapsed)
{
	double spared;

	/* Only where the heap itself chose to make young cells. */
	if (heap->young_from == 0U || heap->young_off)
		return;

	/* The trial goes on until its last collection. */
	heap->trial_made += made;
	heap->trial_promoted += heap->promoted_bytes;
	heap->trial_us += elapsed;
	heap->trial_minors++;
	if (heap->trial_minors < HEAP_TRIAL_MINORS)
		return;

	/* The time of the major collections for the bytes that did not become old: what a script waited for, so without the sweeps done while the thread waited (vm_heap_idle_sweep). */
	spared = 0.0;
	if (heap->trial_made > heap->trial_promoted)
		spared = (double)(heap->last_collect_us + heap->last_sweep_us) * (double)(heap->trial_made - heap->trial_promoted) / (double)heap->collect_at;

	/* A good one starts the next with no wait in store; a failed one stops the young cells. */
	if ((double)heap->trial_us <= spared) {
		heap->young_wait = HEAP_TRIAL_WAIT;
	} else {
		heap_young_stop(heap);
		heap_barrier_range(heap);
	}

	/* The next trial counts anew. */
	heap->trial_minors = 0;
	heap->trial_made = 0;
	heap->trial_promoted = 0;
	heap->trial_us = 0;
}

/*
 * Sets the size of the young pool in blocks: eden_blocks where young cells
 * are made and survivor_blocks for each survivor space (0 Eden blocks: the
 * heap makes no young cells).  It does not turn the young cells on, which only
 * the environment does (VM_GC_YOUNG, whose sizes then hold instead of these).
 */
void
vm_heap_set_young(
	struct vm_heap *heap,
	unsigned eden_blocks,
	unsigned survivor_blocks)
{
	/* The pool is taken already, or the environment chose for the tests. */
	if (heap->pool_count != 0U || getenv("VM_GC_YOUNG") != NULL)
		return;

	/* No young cells, or the pool's blocks. */
	if (eden_blocks == 0U) {
		heap->young_none = 1;
		heap->young_off = 1;
		return;
	}
	if (survivor_blocks == 0U)
		survivor_blocks = 1U;
	heap->eden_budget = eden_blocks;
	heap->survivor_budget = survivor_blocks;
}

/* The test of the minor collections: one runs every so many young cells (0: when Eden is full). */
void
vm_heap_set_minor_every(
	struct vm_heap *heap,
	size_t every)
{
	/* The number, and the count to it. */
	heap->minor_every = every;
	heap->minor_countdown = every;
}

/* The test of pinning: so many young blocks of a thousand are taken as pinned (0: none). */
void
vm_heap_set_pin_test(
	struct vm_heap *heap,
	unsigned permille)
{
	/* The share. */
	heap->pin_permille = permille;
}

/* The test of a full heap: every copy of a young cell to the old cells fails from the given one on (0: none), counted from now. */
void
vm_heap_set_fail_promote(
	struct vm_heap *heap,
	size_t from)
{
	/* The number, and the count to it. */
	heap->fail_promote = from;
	heap->promote_attempts = 0;
}

/* Sets the most minor collections a young cell lives through before it is made old (0: every survivor is made old). */
void
vm_heap_set_tenure(
	struct vm_heap *heap,
	unsigned max)
{
	/* At most the age a cell can have. */
	if (max > VM_AGE_MAX)
		max = VM_AGE_MAX;
	heap->tenure_max = max;
}

/*
 * Runs a mode of the self-test of the just-in-time compilers' code memory
 * (vm_jit_selftest): 0 passed, a positive stage that failed, -1 not
 * supported; *detail what the mode counted.
 */
int
vm_heap_jit_selftest(
	struct vm_heap *heap,
	unsigned mode,
	int64_t *detail)
{
	int failed;

	/* The mode, on the heap. */
	failed = vm_jit_selftest(heap, mode, detail);
	return failed;
}

/* Reports the mode of the just-in-time compilers in effect in the heap (0 the interpreter only). */
uint32_t
vm_heap_jit_mode(
	const struct vm_heap *heap)
{
	/* The mode, which a lasting failure of the code region turns to 0. */
	return heap->jit.mode;
}

/* Reports how many minor collections the heap ran. */
size_t
vm_heap_minor_collections(
	const struct vm_heap *heap)
{
	/* The count. */
	return heap->minor_collections;
}

/* Runs a minor collection now, when the heap has young cells and may collect. */
void
vm_heap_minor_collect(
	struct vm_heap *heap)
{
	/* The collection (it does nothing while the heap may not collect). */
	heap_minor(heap, 0);
}

/*
 * Takes the young pool: one aligned region of eden + 2 survivor blocks, all
 * free, in the range of the write barrier.  Reports ENOMEM, after which the
 * heap makes its cells old until a major collection tries again
 * (heap_young_start).
 */
static int
heap_pool_create(
	struct vm_heap *heap)
{
	struct vm_block *block;
	void *memory;
	size_t count;
	uint32_t index;
	int error;

	/* The region, aligned to a block so that a cell's block is its address rounded down. */
	count = (size_t)heap->eden_budget + 2U * (size_t)heap->survivor_budget;
	error = wb_os_aligned_alloc(VM_BLOCK_SIZE, count * VM_BLOCK_SIZE, &memory);
	if (error != 0) {
		heap_young_stop(heap);
		return ENOMEM;
	}

	/* Every block starts free, the lowest taken first. */
	heap->young_base = (uintptr_t)memory;
	heap->young_size = count * VM_BLOCK_SIZE;
	heap->pool_count = (uint32_t)count;
	heap->free_count = (uint32_t)count;
	heap->pool_free = NULL;
	heap->pool_used = NULL;
	for (index = heap->pool_count; index > 0U; index--) {
		block = heap_pool_block(heap, index - 1U);
		memset(block, 0, sizeof(*block));
		block->role = VM_ROLE_FREE;
		block->next = heap->pool_free;
		heap->pool_free = block;
	}
	heap_note_range(heap, heap->young_base, heap->young_base + heap->young_size);
	wb_stats_memory_add(WB_MEMORY_JS, (int64_t)heap->young_size);

	/* The barrier remembers the old cells that may refer to young ones: every target and owner in the pool is young to it. */
	heap_barrier_range(heap);
	return 0;
}

/*
 * Takes a free block of the pool for a role and a size class, before the
 * others in use: its cells follow a byte of age for each, all free (an age
 * is written when its cell is taken).  Returns NULL when none is free.
 */
static struct vm_block *
heap_pool_take(
	struct vm_heap *heap,
	uint32_t role,
	unsigned size_class)
{
	struct vm_block *block;
	size_t header;
	uint32_t count;

	/* The block freed last (under the checks, first). */
	block = heap->pool_free;
	if (block == NULL)
		return NULL;
	heap->pool_free = block->next;
	heap->free_count--;

	/* The header, the pins, the ages and the cells, which are as many as fit after a byte of age each. */
	memset(block, 0, sizeof(*block));
	block->next = heap->pool_used;
	heap->pool_used = block;
	memset(block->cards, VM_HEAP_CARD_CLEAN, sizeof(block->cards));
	block->clean = 1U;
	block->role = role;
	block->size_class = size_class;
	block->cell_size = heap_class_sizes[size_class];
	block->cell_recip = VM_CELL_RECIP(block->cell_size);
	header = sizeof(*block) + VM_BLOCK_CELLS_MAX / 8U;
	count = (uint32_t)((VM_BLOCK_SIZE - header) / (block->cell_size + 1U));
	block->first_offset = (uint32_t)((header + count + VM_CELL_ALIGN - 1U) & ~(size_t)(VM_CELL_ALIGN - 1U));
	block->cell_count = (VM_BLOCK_SIZE - block->first_offset) / block->cell_size;
	if (block->cell_count > count)
		block->cell_count = count;
	block->pinned = (uint8_t *)block + sizeof(*block);
	memset(block->pinned, 0, VM_BLOCK_CELLS_MAX / 8U);
	block->ages = (uint8_t *)block + header;
	block->state = VM_BLOCK_SWEPT;
	return block;
}

/* Gives a block of the pool, which its caller took out of the chain of those in use, back: its cells are gone (and, under a check, its bytes poisoned). */
static void
heap_pool_release(
	struct vm_heap *heap,
	struct vm_block *block)
{
	struct vm_block **link;

	/* A stale reference into it finds the poison under the checks, for as long as there are other free blocks: they are all taken before it. */
	link = &heap->pool_free;
	if (heap->verify != VM_GC_VERIFY_OFF || heap->move_stress) {
		memset((unsigned char *)block + block->first_offset, HEAP_POISON, VM_BLOCK_SIZE - block->first_offset);
		while (*link != NULL)
			link = &(*link)->next;
	}

	/* Free: nothing of its header is read until it is taken again, which starts it anew. */
	block->role = VM_ROLE_FREE;
	block->next = *link;
	*link = block;
	heap->free_count++;
}

/*
 * Makes a young cell in its size class's Eden block, taking the next block
 * with free cells or a free block (and running a minor collection when none
 * is left).  Returns NULL when the cell must be made old: the pool cannot be
 * taken, or no block is left and the heap may not collect.
 */
static struct vm_cell *
heap_alloc_young(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	unsigned size_class)
{
	struct vm_block *block;
	struct vm_cell *cell;

	/* The pool comes with the first young cell. */
	if (heap->pool_count == 0U && heap_pool_create(heap) != 0)
		return NULL;

	/* The test of the minor collections: one every so many young cells. */
	if (heap->minor_every != 0U && heap->lent == 0U && !heap_borrower) {
		heap->minor_countdown--;
		if (heap->minor_countdown == 0U) {
			heap->minor_countdown = heap->minor_every;
			heap_minor(heap, 0);
		}
	}

	/* The next free cell of the class's block, or of the next block that has one. */
	cell = NULL;
	block = heap->eden_current[size_class];
	if (block != NULL)
		cell = heap_young_cell(block, 0U);
	while (cell == NULL) {
		block = heap_eden_block(heap, size_class);
		heap->eden_current[size_class] = block;
		if (block == NULL)
			return NULL;
		cell = heap_young_cell(block, 0U);
	}

	/* Cleared, with its type. */
	memset(cell, 0, block->cell_size);
	cell->type = type;
	if (type->finalize != NULL)
		block->finalizes = 1U;
	heap->live_bytes += block->cell_size;
	heap->young_bytes += block->cell_size;
	return cell;
}

/*
 * Finds the next block of a size class to make young cells in: one with
 * free cells between those that stayed, a free block while a survivor
 * space's blocks stay free for the next minor collection, or either of them
 * after a minor collection.  One runs only once a quarter of Eden was
 * allocated since the last: when pinned cells keep the blocks in other size
 * classes, a class without room has its cells made old until then.  Returns
 * NULL when there is none (the cell is made old).
 */
static struct vm_block *
heap_eden_block(
	struct vm_heap *heap,
	unsigned size_class)
{
	struct vm_block *block;
	size_t made;
	int collected;

	collected = 0;
	for (;;) {
		/* A block the last collection left with free cells. */
		block = heap->eden_partial[size_class];
		if (block != NULL) {
			heap->eden_partial[size_class] = block->unswept_next;
			block->unswept_next = NULL;
			return block;
		}

		/* A free block of Eden's. */
		if (heap->free_count > heap->survivor_budget) {
			block = heap_pool_take(heap, VM_ROLE_YOUNG, size_class);
			if (block != NULL)
				return block;
		}

		/* A minor collection makes room, once, when enough was allocated since the last. */
		made = heap->young_bytes - heap->young_kept + heap->young_diverted;
		if (collected || heap->lent != 0U || heap_borrower || made < (size_t)heap->eden_budget * VM_BLOCK_SIZE / 4U) {
			heap->young_diverted += heap_class_sizes[size_class];
			return NULL;
		}
		collected = 1;
		heap_minor(heap, 0);
	}
}

/* Takes the next free cell of a young block for a cell of an age, in use; NULL when the block has none left. */
static struct vm_cell *
heap_young_cell(
	struct vm_block *block,
	unsigned age)
{
	uint32_t index;

	/* The first cell not in use from where the last look ended (the cells that stayed are passed over). */
	index = block->used;
	while (index < block->cell_count && heap_bit(block->allocated, index)) {
		index++;
		while (index % 8U == 0U && index < block->cell_count && block->allocated[index / 8U] == 0xFFU)
			index += 8U;
	}
	if (index >= block->cell_count) {
		block->used = block->cell_count;
		return NULL;
	}

	/* In use, with its age. */
	block->used = index + 1U;
	heap_set_bit(block->allocated, index);
	block->ages[index] = (uint8_t)age;
	return (struct vm_cell *)heap_block_cell(block, index);
}

/*
 * The age from which the live young cells are made old: the youngest age at
 * which the cells up to it would fill more than the survivor space's target,
 * at least 1 (a new cell stays young once) and at most the heap's most.
 */
static unsigned
heap_tenure_threshold(
	const struct vm_heap *heap)
{
	size_t desired;
	size_t total;
	unsigned age;

	/* Adds the ages, youngest first, until they pass the target. */
	desired = (size_t)heap->survivor_budget * VM_BLOCK_SIZE / 100U * HEAP_SURVIVOR_TARGET;
	total = 0;
	for (age = 0; age < heap->tenure_max; age++) {
		total += heap->live_by_age[age];
		if (total > desired)
			break;
	}

	/* Within the bounds. */
	if (age < 1U)
		age = 1U;
	if (age > heap->tenure_max)
		age = heap->tenure_max;
	return age;
}

/*
 * Traces each old cell whose start lies in a dirty card, marking or fixing,
 * and cleans the card when none of its cells refers to a young cell: most
 * of the dirty cards need only the marking trace.
 */
static void
heap_minor_cards(
	struct vm_heap *heap)
{
	struct vm_block *block;
	struct vm_block *next_block;
	struct vm_large *large;
	struct vm_large *next_large;
	struct vm_cell *cell;
	uint32_t first;
	uint32_t last;
	uint32_t index;
	uint32_t card;
	size_t scanned;
	size_t left;
	int dirty;

	/* The blocks with a dirty card, of which those that keep one are chained again. */
	scanned = 0;
	left = 0;
	next_block = heap->dirty_blocks;
	heap->dirty_blocks = NULL;
	while (next_block != NULL) {
		block = next_block;
		next_block = block->dirty_next;
		dirty = 0;
		for (card = 0; card < VM_HEAP_CARDS; card++) {
			/* Eight clean cards are passed at once. */
			if (card % 8U == 0U && heap_word(block->cards, card) == HEAP_CARDS_ALL_CLEAN) {
				card += 7U;
				continue;
			}
			if (block->cards[card] != VM_HEAP_CARD_DIRTY)
				continue;

			/* The cells that start in the card (an unswept block's: those the last major collection left alive). */
			vm_block_card_cells(block, card, &first, &last);
			heap->young_seen = 0;
			for (index = first; index < last; index++) {
				if (!heap_bit(block->allocated, index))
					continue;
				if (block->state == VM_BLOCK_UNSWEPT && !heap_bit(block->marked, index))
					continue;
				cell = (struct vm_cell *)heap_block_cell(block, index);
				if (cell->type == NULL || cell->type->trace == NULL)
					continue;
				heap->tracing = cell;
				cell->type->trace(heap, cell);
			}

			/* A card whose cells refer to no young cell is clean. */
			scanned++;
			if (heap->young_seen) {
				dirty = 1;
				left++;
			} else {
				block->cards[card] = VM_HEAP_CARD_CLEAN;
			}
		}
		block->clean = 1U;
		if (dirty)
			heap_dirty_block(heap, block);
	}

	/* The large cells with a dirty card, chained again when it stays dirty. */
	next_large = heap->dirty_large;
	heap->dirty_large = NULL;
	while (next_large != NULL) {
		large = next_large;
		next_large = large->dirty_next;
		large->card = VM_HEAP_CARD_CLEAN;
		cell = heap_large_cell(large);
		heap->young_seen = 0;
		if (cell->type != NULL && cell->type->trace != NULL) {
			heap->tracing = cell;
			cell->type->trace(heap, cell);
		}
		if (heap->young_seen)
			heap_dirty_large(heap, large);
	}
	heap->tracing = NULL;
	heap->young_seen = 0;

	/* The cards of the blocks, traced and still dirty. */
	wb_stats_add(WB_STAT_JS_GC_CARDS_SCANNED, (int64_t)scanned);
	wb_stats_add(WB_STAT_JS_GC_CARDS_DIRTY, (int64_t)left);
}

/*
 * The roots of a minor collection, marking or fixing: the root slots, the
 * microtasks, every tracer, the cells traced whole (a young one is pinned),
 * and the old cells in dirty cards.
 */
static void
heap_minor_roots(
	struct vm_heap *heap,
	int fixing)
{
	struct vm_tracer_entry *entries;
	struct vm_cell ***slots;
	struct vm_cell **cells;
	struct vm_block *block;
	struct vm_cell *cell;
	size_t index;

	/* The root slots. */
	slots = heap->roots.items;
	for (index = 0; index < heap->roots.count; index++)
		vm_heap_visit(heap, slots[index]);

	/* The slots C code keeps its values in. */
	heap_pins_visit(heap);

	/* The microtasks and every tracer. */
	vm_jobs_trace(heap);
	entries = heap->tracers.items;
	for (index = 0; index < heap->tracers.count; index++) {
		heap->tracing_tracer = entries[index].tracer;
		entries[index].tracer(heap, entries[index].context);
	}
	heap->tracing_tracer = NULL;

	/* The cells traced whole: a young one stays where it is, an old one is traced. */
	cells = heap->always.items;
	for (index = 0; index < heap->always.count; index++) {
		cell = cells[index];
		block = heap_pool_of(heap, (uintptr_t)cell);
		if (block != NULL) {
			if (!fixing)
				heap_mark_cell(heap, cell, HEAP_REACH_PIN | HEAP_REACH_PRECISE);
			continue;
		}
		if (cell->type != NULL && cell->type->trace != NULL) {
			heap->tracing = cell;
			cell->type->trace(heap, cell);
			heap->tracing = NULL;
		}
	}

	/* The dirty cards. */
	heap_minor_cards(heap);
}

/* Takes a cell of a TO block of the size class for a survivor of an age; NULL when the survivor space is full. */
static struct vm_cell *
heap_to_cell(
	struct vm_heap *heap,
	unsigned size_class,
	unsigned age)
{
	struct vm_block *block;
	struct vm_cell *cell;

	/* The next cell of the class's TO block. */
	block = heap->to_current[size_class];
	cell = NULL;
	if (block != NULL)
		cell = heap_young_cell(block, age);
	if (cell != NULL)
		return cell;

	/* The first cell of a new block within the survivor space. */
	if (heap->to_count >= heap->survivor_budget)
		return NULL;
	block = heap_pool_take(heap, VM_ROLE_TO, size_class);
	if (block == NULL)
		return NULL;
	heap->to_count++;
	heap->to_current[size_class] = block;
	cell = heap_young_cell(block, age);
	return cell;
}

/* Tells whether the test of pinning takes the cells of the next young block as pinned. */
static int
heap_minor_pin_test(
	struct vm_heap *heap)
{
	/* No test runs. */
	if (heap->pin_permille == 0U)
		return 0;

	/* So many blocks of a thousand. */
	heap->pin_seed = heap->pin_seed * 1103515245U + 12345U;
	return (heap->pin_seed >> 16) % 1000U < heap->pin_permille;
}

/*
 * Copies the live young cells that are not pinned: one younger than the
 * threshold to the survivor space while it has room, any other to the old
 * cells (else to the survivor space).  The old place forwards to the copy.
 * A pinned cell, and one with no room for its copy, stays where it is, a
 * minor collection older, and its block is one of the survivors'.
 */
static void
heap_minor_evacuate(
	struct vm_heap *heap)
{
	struct vm_forwarded *forwarded;
	struct vm_block *block;
	struct vm_cell *cell;
	struct vm_cell *to;
	uint32_t index;
	uint32_t at;
	unsigned live;
	unsigned bit;
	size_t cells;
	size_t blocks;
	int pinned;
	int stays;

	/* Each block with live young cells (the blocks taken for the copies come before the ones left to look at). */
	cells = 0;
	blocks = 0;
	for (block = heap->pool_used; block != NULL; block = block->next) {
		if (block->role != VM_ROLE_YOUNG || block->live == 0U)
			continue;
		pinned = heap_minor_pin_test(heap);
		stays = 0;

		/* Each live cell, a byte of the bitmap at a time. */
		for (at = 0; at < (block->cell_count + 7U) / 8U; at++) {
			if (at % 8U == 0U && heap_word(block->marked, at) == 0U) {
				at += 7U;
				continue;
			}
			live = block->marked[at];
			for (bit = 0; live != 0U; bit++, live >>= 1) {
				if ((live & 1U) == 0U)
					continue;
				index = at * 8U + bit;
				cell = (struct vm_cell *)heap_block_cell(block, index);

				/* A copy, unless the cell is pinned. */
				to = NULL;
				if (!pinned && !heap_bit(block->pinned, index)) {
					to = heap_minor_target(heap, block, cell, block->ages[index]);
					if (to == NULL)
						heap->promotion_failed = 1;
				}

				/* Without one it stays, a minor collection older. */
				if (to == NULL) {
					stays = 1;
					cells++;
					if (block->ages[index] < VM_AGE_MAX)
						block->ages[index]++;
					continue;
				}

				/* The copy; the old place forwards to it. */
				memcpy(to, cell, block->cell_size);
				if (cell->type->finalize != NULL)
					((struct vm_block *)((uintptr_t)to & ~(uintptr_t)VM_HEAP_BLOCK_MASK))->finalizes = 1U;
				forwarded = (struct vm_forwarded *)cell;
				forwarded->cell.type = &vm_forwarded_type;
				forwarded->to = to;
			}
		}

		/* A block that cells stay in is one of the survivors'. */
		if (stays) {
			block->role = VM_ROLE_TO;
			blocks++;
		}
	}

	/* What stayed. */
	wb_stats_add(WB_STAT_JS_GC_PINNED_COUNT, (int64_t)cells);
	wb_stats_add(WB_STAT_JS_GC_PINNED_BLOCKS, (int64_t)blocks);
}

/*
 * Finds the place a live young cell of an age is copied to: the survivor
 * space while the cell is younger than the threshold, the old cells
 * otherwise (or when the survivor space is full), and the survivor space
 * after all when the old cells have no room.  Returns NULL when there is
 * none.
 */
static struct vm_cell *
heap_minor_target(
	struct vm_heap *heap,
	const struct vm_block *block,
	const struct vm_cell *cell,
	unsigned age)
{
	struct vm_cell *to;
	unsigned older;
	unsigned eager;
	int error;

	/* A cell younger than the threshold stays young. */
	older = age;
	if (older < VM_AGE_MAX)
		older++;
	if (age < heap->tenure_threshold) {
		to = heap_to_cell(heap, block->size_class, older);
		if (to != NULL)
			return to;
	}

	/* Otherwise it is made old (unless the test makes the copy fail). */
	to = NULL;
	heap->promote_attempts++;
	if (heap->fail_promote == 0U || heap->promote_attempts < heap->fail_promote) {
		eager = cell->type != NULL && cell->type->finalize != NULL && (cell->type->flags & VM_CELL_LAZY_SWEEP) == 0U;
		to = heap_take_cell(heap, block->size_class, eager);
	}

	/* No old cell for it: the survivor space. */
	if (to == NULL)
		return heap_to_cell(heap, block->size_class, older);

	/* Kept for the fixing of its slots (one made old for the lack of room, not for its age, is premature). */
	heap->promoted_bytes += block->cell_size;
	if (age < heap->tenure_max)
		heap->premature_bytes += block->cell_size;
	error = wb_vector_push(&heap->promoted, &to);
	if (error != 0) {
		fprintf(stderr, "browser: gc: out of memory for the list of cells made old (%lu and more items of %lu bytes)\n",
		    (unsigned long)heap->promoted.count + 1U, (unsigned long)heap->promoted.item_size);
		abort();
	}

	/* The old cell. */
	return to;
}

/* Fixes the slots of the cells made old, and dirties the card of each that still refers to a young cell. */
static void
heap_minor_fix_promoted(
	struct vm_heap *heap)
{
	struct vm_cell **cells;
	struct vm_block *block;
	struct vm_cell *cell;
	size_t item;

	/* Each cell made old, at its new place. */
	cells = heap->promoted.items;
	for (item = 0; item < heap->promoted.count; item++) {
		cell = cells[item];
		if (cell->type == NULL || cell->type->trace == NULL)
			continue;
		heap->young_seen = 0;
		heap->tracing = cell;
		cell->type->trace(heap, cell);
		if (heap->young_seen) {
			block = (struct vm_block *)((uintptr_t)cell & ~(uintptr_t)VM_HEAP_BLOCK_MASK);
			block->cards[((uintptr_t)cell & VM_HEAP_BLOCK_MASK) >> VM_HEAP_CARD_SHIFT] = VM_HEAP_CARD_DIRTY;
			if (block->clean)
				heap_dirty_block(heap, block);
		}
	}
	heap->tracing = NULL;
	heap->young_seen = 0;
	wb_vector_clear(&heap->promoted);
}

/* Fixes the slots of the survivors, copied or not (a place a copy left has nothing to trace). */
static void
heap_minor_fix_to(
	struct vm_heap *heap)
{
	struct vm_block *block;
	struct vm_cell *cell;
	uint32_t index;

	/* Each TO block, each cell copied into it. */
	for (block = heap->pool_used; block != NULL; block = block->next) {
		if (block->role != VM_ROLE_TO)
			continue;
		for (index = 0; index < block->cell_count; index++) {
			if (index % 64U == 0U && heap_word(block->allocated, index / 8U) == 0U) {
				index += 63U;
				continue;
			}
			if (!heap_bit(block->allocated, index))
				continue;
			cell = (struct vm_cell *)heap_block_cell(block, index);
			if (cell->type == NULL || cell->type->trace == NULL)
				continue;
			heap->tracing = cell;
			cell->type->trace(heap, cell);
		}
	}
	heap->tracing = NULL;
}

/*
 * The check of the marks while a minor collection fixes the slots: a young
 * cell a slot refers to was copied, or stays in a block of the survivors.
 * One that is neither, or that was freed, is a cell the marks missed, whose
 * place the next cell would take.
 */
static void
heap_verify_marked(
	const struct vm_heap *heap,
	const struct vm_block *block,
	const struct vm_cell *cell)
{
	uint32_t index;
	int live;

	/* Freed as a dead cell. */
	index = vm_block_cell_index(block, (uint32_t)((const unsigned char *)cell - (const unsigned char *)block - block->first_offset));
	live = heap_bit(block->allocated, index);
	if (!live)
		heap_report_stale(heap, cell, "a young cell the marks missed");

	/* Left behind in a block that is about to be freed. */
	if (block->role == VM_ROLE_YOUNG && cell->type != &vm_forwarded_type)
		heap_report_stale(heap, cell, "a young cell the marks missed");
}

/* Poisons the free places of a block that keeps cells, where a stale reference then finds no cell; one a cell moved from keeps that cell's type for the report. */
static void
heap_poison_free(
	struct vm_block *block)
{
	struct heap_moved *moved;
	uint32_t index;
	int live;

	/* Each place without a cell. */
	for (index = 0; index < block->cell_count; index++) {
		live = heap_bit(block->allocated, index);
		if (live)
			continue;
		moved = (struct heap_moved *)(void *)heap_block_cell(block, index);
		if (moved->cell.type != &heap_moved_type)
			moved->was = NULL;
		moved->cell.type = &heap_moved_type;
		memset((unsigned char *)moved + sizeof(*moved), HEAP_POISON, block->cell_size - sizeof(*moved));
	}
}

/*
 * Ends a minor collection's copies: the places the copies left are free
 * cells again (a stale reference to one finds its type), the blocks of the
 * survivors take new cells, and the others are free.  Counts the young
 * bytes.
 */
static void
heap_minor_finish(
	struct vm_heap *heap)
{
	const struct vm_cell_type *type;
	struct vm_block **link;
	struct vm_block *block;
	struct vm_cell *cell;
	uint32_t index;

	/* Each block in use; one that is not the survivors' is free. */
	link = &heap->pool_used;
	while (*link != NULL) {
		block = *link;
		if (block->role == VM_ROLE_YOUNG) {
			*link = block->next;
			heap_pool_release(heap, block);
			continue;
		}
		link = &block->next;
		block->role = VM_ROLE_YOUNG;

		/* The places the copies left, in a block that had live cells before the copies. */
		for (index = 0; block->live != 0U && index < block->cell_count; index++) {
			if (index % 64U == 0U && heap_word(block->allocated, index / 8U) == 0U) {
				index += 63U;
				continue;
			}
			if (!heap_bit(block->allocated, index))
				continue;
			cell = (struct vm_cell *)heap_block_cell(block, index);
			if (cell->type != &vm_forwarded_type)
				continue;
			type = ((struct vm_forwarded *)cell)->to->type;
			((struct heap_moved *)cell)->was = type;
			cell->type = &heap_moved_type;
			heap_clear_bit(block->allocated, index);
		}

		/* New cells are made in the room, so under the checks a stale reference finds the poison until then. */
		if (heap->verify != VM_GC_VERIFY_OFF || heap->move_stress)
			heap_poison_free(block);
	}
	heap->to_count = 0;
	memset(heap->to_current, 0, sizeof(heap->to_current));

	/* The blocks that take the next cells. */
	heap->young_bytes = heap_young_settle(heap);
	heap->young_kept = heap->young_bytes;
	heap->young_diverted = 0;
}

/*
 * Goes over the young blocks after a collection: one without a cell in use
 * is free, one with free cells is taken again by the cells of its size
 * class.  Reports the bytes of the cells in use.
 */
static size_t
heap_young_settle(
	struct vm_heap *heap)
{
	struct vm_block **link;
	struct vm_block *block;
	size_t bytes;
	uint32_t live;

	/* No block is being filled now. */
	memset(heap->eden_current, 0, sizeof(heap->eden_current));
	memset(heap->eden_partial, 0, sizeof(heap->eden_partial));

	/* Each young block. */
	bytes = 0;
	link = &heap->pool_used;
	while (*link != NULL) {
		block = *link;
		live = heap_count_bits(block->allocated, block->cell_count);
		if (live == 0U) {
			*link = block->next;
			heap_pool_release(heap, block);
			continue;
		}
		link = &block->next;
		bytes += (size_t)live * block->cell_size;

		/* Its free cells are looked for from the first. */
		block->used = 0;
		if (live < block->cell_count) {
			block->unswept_next = heap->eden_partial[block->size_class];
			heap->eden_partial[block->size_class] = block;
		}
	}
	return bytes;
}

/* Counts the set bits of a block's bitmap of count cells (no bit after them is set). */
static uint32_t
heap_count_bits(
	const uint8_t *bits,
	uint32_t count)
{
	uint64_t word;
	uint32_t total;
	uint32_t at;

	/* 64 bits at a time: the sums of 2, 4 and 8 bits side by side, then of the bytes. */
	total = 0;
	for (at = 0; at < (count + 7U) / 8U; at += 8U) {
		word = heap_word(bits, at);
		if (word == 0U)
			continue;
		word -= (word >> 1) & 0x5555555555555555ULL;
		word = (word & 0x3333333333333333ULL) + ((word >> 2) & 0x3333333333333333ULL);
		word = (word + (word >> 4)) & 0x0F0F0F0F0F0F0F0FULL;
		total += (uint32_t)((word * 0x0101010101010101ULL) >> 56);
	}
	return total;
}

/*
 * Checks the write barrier at the start of a minor collection: each old cell
 * whose card is clean (and that is not traced whole) must refer to no young
 * cell (a store without its barrier is named and aborts, or is counted).
 */
static void
heap_verify_young(
	struct vm_heap *heap)
{
	struct vm_block *block;
	struct vm_large *large;
	struct vm_cell *cell;
	uint8_t *card;
	uint32_t index;
	size_t item;

	/* The small old cells. */
	for (block = heap->blocks; block != NULL; block = block->next) {
		for (index = 0; index < block->cell_count; index++) {
			if (!heap_bit(block->allocated, index))
				continue;
			if (block->state == VM_BLOCK_UNSWEPT && !heap_bit(block->marked, index))
				continue;
			cell = (struct vm_cell *)heap_block_cell(block, index);
			card = &block->cards[((uintptr_t)cell - (uintptr_t)block) >> VM_HEAP_CARD_SHIFT];
			if (*card == VM_HEAP_CARD_DIRTY && block->clean)
				heap_report_stale(heap, cell, "a dirty card of a block that is not chained");
			if (*card == VM_HEAP_CARD_DIRTY || cell->type == NULL || cell->type->trace == NULL)
				continue;
			if (heap_verify_skips(heap, cell))
				continue;
			heap->verify_owner = cell;
			heap->verify_card = card;
			cell->type->trace(heap, cell);
		}
	}

	/* The large cells. */
	for (item = 0; item < heap->large_count; item++) {
		large = heap->large[item];
		cell = heap_large_cell(large);
		if (large->card == VM_HEAP_CARD_DIRTY || cell->type == NULL || cell->type->trace == NULL)
			continue;
		if (heap_verify_skips(heap, cell))
			continue;
		heap->verify_owner = cell;
		heap->verify_card = &large->card;
		cell->type->trace(heap, cell);
	}
	heap->verify_owner = NULL;
	heap->verify_card = NULL;
}

/*
 * Checks the young pool at the end of a minor collection: the free blocks
 * are as many as counted, and each cell left is of a type that may be young
 * (not one made old, not an atom, not the place a copy left) and has lived
 * through this collection.  One that is not is a fault of the collector.
 */
static void
heap_verify_pool(
	struct vm_heap *heap)
{
	const struct vm_string *string;
	struct vm_block *block;
	struct vm_cell *cell;
	uint32_t number;
	uint32_t index;
	uint32_t free_blocks;
	int fault;

	/* Each block, each cell in use. */
	free_blocks = 0;
	fault = 0;
	for (number = 0; number < heap->pool_count; number++) {
		block = heap_pool_block(heap, number);
		if (block->role == VM_ROLE_FREE) {
			free_blocks++;
			continue;
		}
		if (block->role != VM_ROLE_YOUNG)
			fault = 1;
		for (index = 0; index < block->cell_count; index++) {
			if (!heap_bit(block->allocated, index))
				continue;
			cell = (struct vm_cell *)heap_block_cell(block, index);
			if (cell->type == NULL || !heap_movable(heap, cell)) {
				fault = 1;
				continue;
			}
			string = (const struct vm_string *)cell;
			if (cell->type == &vm_string_type && (string->flags & VM_STRING_ATOM) != 0U)
				fault = 1;
			if (block->ages[index] == 0U || block->ages[index] > VM_AGE_MAX)
				fault = 1;
		}
	}

	/* The count of the free blocks. */
	if (free_blocks != heap->free_count)
		fault = 1;
	if (fault) {
		fprintf(stderr, "browser: gc verify: a young block holds a cell that may not be young, or is miscounted\n");
		abort();
	}
}

/*
 * A minor collection: marks the young cells the roots and the old cells in
 * dirty cards reach, copies the live ones (to the survivor space or the old
 * cells; a pinned one stays where it is), fixes the slots, and frees the
 * rest of the young blocks.  With promote_all every live young cell that is
 * not pinned is made old (the start of a major collection).  It does nothing
 * while the heap may not collect; a major collection follows when a copy
 * found no room or the old cells grew past the threshold.
 */
static void
heap_minor(
	struct vm_heap *heap,
	int promote_all)
{
	struct vm_block *block;
	size_t young;
	size_t made;
	int64_t started;
	int64_t elapsed;
	int major;

	/* Only with young cells (or cards to keep for them), outside a collection, and not while the heap is lent. */
	if (heap->pool_count == 0U || heap->head.owner_size == 0U || heap->collecting || heap->lent != 0U || heap_borrower)
		return;

#if HEAP_FAKE_FRAMES
	/* The collector reads the poisoned places (a major collection that begins with this one has let go of them). */
	if (heap->move_dead != 0U && !promote_all)
		heap_guard_poison(heap, 0);
#endif
	heap->collecting = 1;
	started = wb_stats_now_us();
	PORTABLE_SPILL_REGISTERS();

	/* The check of the barrier reads the old cells first. */
	if (heap->verify != VM_GC_VERIFY_OFF && heap->verify_armed)
		heap_verify_young(heap);
	heap->verify_armed = 1;

	/* The marks of the young blocks start clear. */
	heap->minor = 1;
	heap->head.reach_base = heap->young_base;
	heap->head.reach_size = heap->young_size;
	heap->promotion_failed = 0;
	heap->promoted_bytes = 0;
	heap->premature_bytes = 0;
	memset(heap->live_by_age, 0, sizeof(heap->live_by_age));
	for (block = heap->pool_used; block != NULL; block = block->next) {
		memset(block->marked, 0, (block->cell_count + 7U) / 8U);
		memset(block->pinned, 0, (block->cell_count + 7U) / 8U);
		block->live = 0;
	}

	/* Marks: the roots, the stack, what they reach, and the weak cells. */
	heap->head.gc_phase = VM_GC_PHASE_MARK;
	heap_minor_roots(heap, 0);
	heap_scan_stack(heap);
	heap_drain(heap);
	heap_settle_weak(heap);

	/* The dead young cells are finalized before any cell moves. */
	for (block = heap->pool_used; block != NULL; block = block->next)
		heap_finalize_dead(heap, block);

	/* The copies. */
	heap->tenure_threshold = promote_all ? 0U : heap_tenure_threshold(heap);
	heap_minor_evacuate(heap);

	/* The slots that refer to the cells that moved. */
	heap->head.gc_phase = VM_GC_PHASE_FIX;
	heap_minor_roots(heap, 1);
	heap_minor_fix_promoted(heap);
	heap_minor_fix_to(heap);
	heap->head.gc_phase = VM_GC_PHASE_NONE;
	heap->minor = 0;
	heap_reach_all(heap);

	/* The young blocks left are free, and the counts. */
	young = heap->young_bytes;
	made = young - heap->young_kept;
	heap_minor_finish(heap);

	/* The check again, of the cards this collection cleaned and of the cells it left young. */
	if (heap->verify != VM_GC_VERIFY_OFF) {
		heap_verify_young(heap);
		heap_verify_pool(heap);
	}
	heap->live_bytes = heap->live_bytes - young + heap->young_bytes + heap->promoted_bytes;
	heap->allocated_since += heap->promoted_bytes;
	heap->minor_collections++;
	elapsed = wb_stats_now_us() - started;
	wb_stats_add(WB_STAT_JS_GC_MINOR_COUNT, 1);
	wb_stats_add(WB_STAT_JS_GC_MINOR_US, elapsed);
	wb_stats_max(WB_STAT_JS_GC_MINOR_MAX_US, elapsed);
	wb_stats_add(WB_STAT_JS_GC_PROMOTED_BYTES, (int64_t)heap->promoted_bytes);
	if (!promote_all) {
		wb_stats_add(WB_STAT_JS_GC_PREMATURE_BYTES, (int64_t)heap->premature_bytes);
		wb_stats_set(WB_STAT_JS_GC_TENURING_THRESHOLD, (int64_t)heap->tenure_threshold);
	}
	wb_stats_add(WB_STAT_JS_GC_SURVIVOR_BYTES, (int64_t)heap->young_bytes);
	if (heap->promotion_failed)
		wb_stats_add(WB_STAT_JS_GC_PROMOTION_FAILED, 1);
	heap->collecting = 0;

#if HEAP_FAKE_FRAMES
	/* The program is not to touch the poisoned places. */
	if (heap->move_dead != 0U && !promote_all)
		heap_guard_poison(heap, 1);
#endif

	/* Whether the young cells are worth their copies here (the start of a major collection says nothing of it). */
	if (!promote_all)
		heap_young_judge(heap, made, elapsed);

	/* A major collection when a copy found no room or the old cells grew past the threshold. */
	major = heap->promotion_failed || heap->allocated_since >= heap->collect_at;
	if (!promote_all && major)
		vm_heap_collect(heap);
}

/* Sweeps the young cells that stayed young in a major collection: finalizes the dead ones, and frees a block left empty. */
static void
heap_sweep_young(
	struct vm_heap *heap)
{
	struct vm_block *block;

	/* Each young block's dead cells. */
	for (block = heap->pool_used; block != NULL; block = block->next)
		heap_finalize_dead(heap, block);

	/* The blocks' free cells, and the live bytes. */
	heap->young_bytes = heap_young_settle(heap);
	heap->young_kept = heap->young_bytes;
	heap->live_bytes += heap->young_bytes;
}
