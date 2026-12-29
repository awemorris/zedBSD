/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of the engine still call by the names of the older heap, on
 * the heap of vm/cell.h (vm/heap-bridge.h).
 *
 * A function here goes with the last call of it.  Each does what its older
 * one is called for, by what the heap has now: none is a part of the heap.
 */

#include "vm/internal.h"

#if VM_HEAP_NEW

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Forward declarations. */
static struct vm_visitor *bridge_visitor(struct vm_heap *heap);
static void bridge_by_value(const struct vm_cell *cell);
static void bridge_weak_one(struct vm_visitor *visitor, struct vm_cell *cell, const struct vm_weak_type *type, int what);
static void bridge_weak_all(struct vm_visitor *visitor, int what);
static void bridge_weak_fixed(struct heap_space *space, struct vm_cell *cell, void *context);
static struct vm_cell *bridge_find_between(unsigned char *place, const unsigned char *end, uintptr_t word);
static void bridge_find_fixed(struct heap_space *space, struct vm_cell *cell, void *context);

/* State for a walk over fixed cells looking for one that holds a given address. */
struct bridge_find_state {
	uintptr_t word;
	struct vm_cell *found;
};

/* What vm_heap_add_weak does with a cell in a marking: puts it in the list, or, where the list had no memory and the marked cells are walked for it, has it visited or cleared at once. */
#define BRIDGE_WEAK_LIST	0
#define BRIDGE_WEAK_VISIT	1
#define BRIDGE_WEAK_CLEAR	2

/* How many stale objects an entry follows before asking for a collection of all the cells, and how many for each estimated live cell. */
#define BRIDGE_FOLLOWS_LEAST	65536U
#define BRIDGE_FOLLOWS_PER_CELL	4U
#define BRIDGE_CELL_BYTES	64U

/*
 * Makes a cell of size bytes, all zero after the header: a fixed one where its
 * type frees something or C code keeps its address, else one that may move.
 *
 * Returns NULL without memory.
 */
void *
vm_heap_alloc(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	size_t size)
{
	struct vm_cell *cell;

	/* The heap clears a fixed cell itself. */
	if (type->finalize != NULL || (type->flags & (VM_CELL_PRETENURE | VM_CELL_FIXED)) != 0U)
		return vm_cell_new_fixed(heap, type, size);

	/* The smallest cell of the older heap may be a header of its own, which is smaller than one of this. */
	cell = vm_cell_new(heap, type, size);
	if (cell == NULL)
		return NULL;

	/* The callers write only what is not to be zero. */
	memset(cell + 1, 0, size - sizeof(*cell));
	return cell;
}

/*
 * Makes a cell that never moves, whatever its type says.
 */
void *
vm_heap_alloc_old(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	size_t size)
{
	/* A fixed one. */
	return vm_cell_new_fixed(heap, type, size);
}

/*
 * Begins and ends a scope in which the cells were made old.  They need not be:
 * what keeps one that may move visits it in a slot.
 */
void
vm_heap_pretenure_begin(
	struct vm_heap *heap)
{
	/* The cells are made as elsewhere. */
	(void)heap;
}

void
vm_heap_pretenure_end(
	struct vm_heap *heap)
{
	/* Nothing began. */
	(void)heap;
}

/* Tells whether a cell is young. */
int
vm_heap_is_young(
	const struct vm_heap *heap,
	const void *cell)
{
	/* The heap's own answer. */
	return vm_cell_is_young(heap, cell);
}

/* Reports the room that a cell of a size has: the size of a cell is a multiple of 8. */
size_t
vm_heap_cell_size(
	size_t size)
{
	/* No more is there than the last bytes of a unit. */
	return (size + 7U) & ~(size_t)7U;
}

/*
 * Counts a read or a write that met a stale object by a value no one has put
 * right.  A collection of all the cells puts right all of them, so one is
 * asked for once as much was lost to them as it costs.
 */
void
vm_heap_followed(
	struct vm_heap *heap)
{
	size_t cells;

	/* The count begins anew after each collection of all the cells. */
	if (heap->space.counts.olds != heap->stale_olds) {
		heap->stale_olds = heap->space.counts.olds;
		heap->stale_follows = 0;
	}

	/* Too few yet to pay for a collection. */
	heap->stale_follows++;
	cells = (heap->space.fixed_used + heap->space.tenure_used) / BRIDGE_CELL_BYTES;
	if (heap->stale_follows < BRIDGE_FOLLOWS_LEAST || heap->stale_follows / BRIDGE_FOLLOWS_PER_CELL < cells)
		return;

	/* Ask the heap to collect the old cells at the next chance. */
	heap_due_raise(&heap->space, HEAP_DUE_FOLLOW);
}

/*
 * Visits a cell by value, of which the caller has no slot the collector may
 * write.  It is one that stays where it is while the walk runs.
 */
void
vm_heap_mark(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	/* The address of a cell is its value, and NULL is none. */
	vm_heap_mark_value(heap, vm_value_cell(cell));
}

/* Visits the cell of a value by value, if it has one. */
void
vm_heap_mark_value(
	struct vm_heap *heap,
	vm_value value)
{
	struct vm_visitor *visitor;
	vm_value slot;

	/* The slot here stands for the caller's. */
	visitor = bridge_visitor(heap);
	slot = value;
	vm_visit_value(visitor, &slot);

	/* The caller would go on with the old address. */
	if (slot != value)
		bridge_by_value(vm_value_as_cell(slot));
}

/* Visits a slot that has the address of a cell, or NULL. */
void
vm_heap_visit(
	struct vm_heap *heap,
	struct vm_cell **slot)
{
	struct vm_visitor *visitor;
	vm_value value;

	/* An address may be narrower than a value. */
	visitor = bridge_visitor(heap);
	value = vm_value_cell(*slot);
	vm_visit_value(visitor, &value);

	/* The slot gets the new one, if there is one: a walk that only looks writes nothing. */
	if (value != vm_value_cell(*slot))
		*slot = vm_value_as_cell(value);
}

/* Visits a slot that has a value. */
void
vm_heap_visit_value(
	struct vm_heap *heap,
	vm_value *slot)
{
	/* The walk that runs has it. */
	vm_visit_value(bridge_visitor(heap), slot);
}

/* Visits a word that may point into a cell, which this heap cannot tell: nothing it runs has such words. */
void
vm_heap_mark_word(
	struct vm_heap *heap,
	uintptr_t word)
{
	(void)heap;

	/* A word that is 0 is none, whatever it is. */
	if (word == 0U)
		return;

	/* The cell would move or go while the word is used. */
	fprintf(stderr, "browser: gc: a word %p is to be looked at that may not be a value\n", (void *)word);
	abort();
}

/* Visits a word that is a value or a number whose bits are no cell's. */
void
vm_heap_visit_word(
	struct vm_heap *heap,
	vm_value *slot)
{
	/* It is asked only while the older heap checks its barrier. */
	vm_visit_value(bridge_visitor(heap), slot);
}

/*
 * Hands over a cell with weak references, a fixed one, which the walk that runs
 * has reached.
 *
 * A marking puts it in the list, and asks it when all else is marked
 * (heap_bridge_weak).  Any other walk visits what the cell holds as if it held
 * it strongly: what may move in its slots, which is all a copy moves, and for a
 * check the fixed cells, too, which must all be there still.
 */
void
vm_heap_add_weak(
	struct vm_heap *heap,
	struct vm_cell *cell,
	const struct vm_weak_type *type)
{
	struct vm_visitor *visitor;
	struct vm_weak_entry entry;
	int error;

	/* The slots. */
	assert((cell->gc & VM_GC_FIXED) != 0U);
	visitor = bridge_visitor(heap);
	if (visitor->phase != HEAP_PHASE_MARK) {
		type->update(heap, cell);
		if (visitor->phase == HEAP_PHASE_CHECK)
			type->visit(heap, cell);
		return;
	}

	/* In a walk that stands for the list, the cell's turn is now. */
	if (heap->weak_walk != BRIDGE_WEAK_LIST) {
		bridge_weak_one(visitor, cell, type, heap->weak_walk);
		return;
	}

	/* One that finds no place is found by such a walk. */
	entry.cell = cell;
	entry.type = type;
	error = wb_vector_push(&heap->weak, &entry);
	if (error != 0)
		heap->weak_lost = 1;
}

/* Tells whether the marking that runs has reached a cell. */
int
vm_heap_is_marked(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	vm_value newest;

	/* One that was replaced is not marked: the one in use is. */
	newest = vm_cell_newest(vm_value_cell(cell));
	return heap_is_marked(&heap->space, vm_value_as_cell(newest));
}

/* Marks the value that a key keeps alive, once the key is reached. */
void
vm_heap_mark_ephemeron(
	struct vm_heap *heap,
	struct vm_cell *key,
	vm_value value)
{
	struct vm_visitor *visitor;
	vm_value newest;
	int marked;

	/* A check looks at the fixed cells by their address, and at the others in their slots (vm_heap_add_weak). */
	visitor = bridge_visitor(heap);
	if (visitor->phase == HEAP_PHASE_CHECK) {
		if ((key->gc & VM_GC_FIXED) != 0U)
			vm_visit_fixed(visitor, key);
		if (vm_value_is_cell(value) && (vm_value_as_cell(value)->gc & VM_GC_FIXED) != 0U)
			vm_visit_fixed(visitor, vm_value_as_cell(value));
		return;
	}

	/* The key is dead, or is reached later. */
	marked = vm_heap_is_marked(heap, key);
	if (!marked)
		return;

	/* The value may be a number, or be reached already. */
	if (!vm_value_is_cell(value))
		return;
	marked = vm_heap_is_marked(heap, vm_value_as_cell(value));
	if (marked)
		return;

	/* Its slot gets the object in use at the end (heap_bridge_weak_end). */
	newest = vm_cell_newest(value);
	vm_visit_value(visitor, &newest);
	heap->weak_any = 1;
}

/*
 * Has each cell with weak references mark what it holds for what is reached by
 * now; reports whether that was anything (struct heap_hooks).
 */
int
heap_bridge_weak(
	struct vm_visitor *visitor)
{
	/* The list grows only when what they mark now is visited. */
	visitor->heap->weak_any = 0;
	bridge_weak_all(visitor, BRIDGE_WEAK_VISIT);
	return visitor->heap->weak_any;
}

/*
 * Has each of them drop what was not reached, and visits the slots it has left,
 * which get the objects in use.  Nobody has the cells afterwards.
 */
void
heap_bridge_weak_end(
	struct vm_visitor *visitor)
{
	struct vm_heap *heap;

	/* All of them. */
	heap = visitor->heap;
	bridge_weak_all(visitor, BRIDGE_WEAK_CLEAR);

	/* The dead ones among them are about to be freed. */
	wb_vector_clear(&heap->weak);
	heap->weak_lost = 0;
}

/*
 * Registers a slot with the address of a cell, or NULL, which every collection
 * visits: 0, or ENOMEM.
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

/* Stops visiting a slot; the last one added is looked at first. */
void
vm_heap_remove_root(
	struct vm_heap *heap,
	struct vm_cell **slot)
{
	struct vm_cell ***slots;
	size_t index;

	/* Finds the slot. */
	slots = heap->roots.items;
	index = heap->roots.count;
	while (index > 0U && slots[index - 1U] != slot)
		index--;

	/* One that is not there is nothing to remove. */
	if (index == 0U)
		return;

	/* Closes the gap with the last one. */
	slots[index - 1U] = slots[heap->roots.count - 1U];
	wb_vector_pop(&heap->roots);
}

/*
 * Registers a function that visits the cells a subsystem has, called with
 * context by every collection: 0, or ENOMEM.
 */
int
vm_heap_add_tracer(
	struct vm_heap *heap,
	vm_tracer tracer,
	void *context)
{
	struct vm_tracer_entry entry;
	int error;

	/* Adds the function to the list. */
	entry.tracer = tracer;
	entry.context = context;
	error = wb_vector_push(&heap->tracers, &entry);
	if (error != 0)
		return error;

	/* Succeeded: it is called until removed. */
	return 0;
}

/* Removes a function registered with the same context; the last one added is looked at first. */
void
vm_heap_remove_tracer(
	struct vm_heap *heap,
	vm_tracer tracer,
	void *context)
{
	struct vm_tracer_entry *entries;
	size_t index;

	/* Finds the pair. */
	entries = heap->tracers.items;
	index = heap->tracers.count;
	while (index > 0U && (entries[index - 1U].tracer != tracer || entries[index - 1U].context != context))
		index--;

	/* One that is not there is nothing to remove. */
	if (index == 0U)
		return;

	/* Closes the gap with the last one. */
	entries[index - 1U] = entries[heap->tracers.count - 1U];
	wb_vector_pop(&heap->tracers);
}

/*
 * Has every copy of the young cells visit a fixed cell, for the stores into it
 * are not told of: 0, or ENOMEM.
 */
int
vm_heap_scan_always(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	int error;

	/* What is looked at after a copy is told here again (heap_bridge_roots). */
	assert((cell->gc & VM_GC_FIXED) != 0U);
	error = wb_vector_push(&heap->always, &cell);
	if (error != 0)
		return error;

	/* Succeeded: the first copy finds it. */
	heap_remember_cell(&heap->space, cell);
	return 0;
}

/* Stops that, before the cell is freed; a cell not in the list is nothing to remove. */
void
vm_heap_scan_always_remove(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_cell **cells;
	size_t index;

	/* Finds the cell. */
	cells = heap->always.items;
	index = heap->always.count;
	while (index > 0U && cells[index - 1U] != cell)
		index--;

	/* It is not there. */
	if (index == 0U)
		return;

	/* Closes the gap with the last one. */
	cells[index - 1U] = cells[heap->always.count - 1U];
	wb_vector_pop(&heap->always);
}

/*
 * Visits what is registered here, as a part of the engine's roots, and puts the
 * cells whose stores are not told of in the remember set for the next copy.
 */
void
heap_bridge_roots(
	struct vm_visitor *visitor)
{
	struct vm_heap *heap;
	struct vm_tracer_entry *entries;
	struct vm_cell ***slots;
	struct vm_cell **cells;
	size_t index;

	/* The slots. */
	heap = visitor->heap;
	slots = heap->roots.items;
	for (index = 0; index < heap->roots.count; index++)
		vm_heap_visit(heap, slots[index]);

	/* The functions. */
	entries = heap->tracers.items;
	for (index = 0; index < heap->tracers.count; index++)
		entries[index].tracer(heap, entries[index].context);

	/* A copy has visited those cells already, for the last one or their making put them in the set, and has begun it anew. */
	if (visitor->phase != HEAP_PHASE_COPY)
		return;

	/* Each is in it again, whether it refers to a young cell or not. */
	cells = heap->always.items;
	for (index = 0; index < heap->always.count; index++)
		heap_remember_cell(&heap->space, cells[index]);
}

/* The heap finishes its sweeps where they begin; the region of machine code may still have work that waits for a time. */
size_t
vm_heap_idle_sweep(
	struct vm_heap *heap,
	uint64_t budget_us)
{
	(void)budget_us;

	/* The thread that has the heap does it, between its rounds. */
	if (!heap->space.collecting && vm_heap_lent_depth(heap) == 0U && !vm_borrower)
		vm_jit_idle(heap);

	/* Nothing is left. */
	return 0;
}

/* The switches of the older heap's tests, which this one has its own for (heap_modes_read). */
void
vm_heap_set_stress(
	struct vm_heap *heap,
	int on)
{
	/* VM_GC_MOVE says how often. */
	(void)heap;
	(void)on;
}

/* The check of the older heap's barrier. */
void
vm_heap_set_verify(
	struct vm_heap *heap,
	int mode,
	size_t every)
{
	(void)every;

	/* Every collection from here on checks the heap. */
	heap->space.modes.verify = (unsigned)mode;
}

/* Reports what the checks have found. */
size_t
vm_heap_verify_violations(
	const struct vm_heap *heap)
{
	/* The count of the heap. */
	return heap->space.counts.faults;
}

/* The test of moving: a copy at every allocation that may collect. */
void
vm_heap_set_move_stress(
	struct vm_heap *heap,
	int on,
	size_t every)
{
	(void)every;

	/* The heap has the same test. */
	heap->space.modes.move = 0;
	if (on)
		heap->space.modes.move = 1U;
}

/* Reports the bytes that were moved, in units of the smallest cell: the heap does not count the cells. */
size_t
vm_heap_moved_cells(
	const struct vm_heap *heap)
{
	/* No fewer than there were cells. */
	return (size_t)((heap->space.counts.copied_bytes + heap->space.counts.promoted_bytes) / HEAP_CELL_MIN);
}

/* Copies the young cells now, where that may be, also when none was made since the last time. */
void
vm_heap_minor_collect(
	struct vm_heap *heap)
{
	/* The heap knows whether it may. */
	heap_young_collect(&heap->space);
}

/* Reports how many copies of the young cells there were. */
size_t
vm_heap_minor_collections(
	const struct vm_heap *heap)
{
	/* The count of the heap. */
	return (size_t)heap->space.counts.copies;
}

/* The young cells of a heap have their size from its making (vm_heap_create). */
void
vm_heap_set_young(
	struct vm_heap *heap,
	unsigned eden_blocks,
	unsigned survivor_blocks)
{
	/* The blocks are the older heap's. */
	(void)heap;
	(void)eden_blocks;
	(void)survivor_blocks;
}

/* So has the least use at which it collects. */
void
vm_heap_set_least(
	struct vm_heap *heap,
	size_t bytes)
{
	/* It is chosen with the sizes. */
	(void)heap;
	(void)bytes;
}

/* The tests of the older heap's young cells have nothing to test here. */
void
vm_heap_set_minor_every(
	struct vm_heap *heap,
	size_t every)
{
	/* VM_GC_MOVE says how often a copy comes. */
	(void)heap;
	(void)every;
}

/* No cell is pinned. */
void
vm_heap_set_pin_test(
	struct vm_heap *heap,
	unsigned permille)
{
	(void)heap;
	(void)permille;
}

/* VM_GC_FAIL has a request for memory fail. */
void
vm_heap_set_fail_promote(
	struct vm_heap *heap,
	size_t from)
{
	(void)heap;
	(void)from;
}

/* VM_GC_AGE says which copy tenures a cell. */
void
vm_heap_set_tenure(
	struct vm_heap *heap,
	unsigned max)
{
	(void)heap;
	(void)max;
}

/* Has a cell with weak references visited or cleared (BRIDGE_WEAK_). */
static void
bridge_weak_one(
	struct vm_visitor *visitor,
	struct vm_cell *cell,
	const struct vm_weak_type *type,
	int what)
{
	/* A round of marking. */
	visitor->owner = cell;
	if (what == BRIDGE_WEAK_VISIT) {
		type->visit(visitor->heap, cell);
		return;
	}

	/* The end: all that is left in its slots is marked. */
	type->clear(visitor->heap, cell);
	type->update(visitor->heap, cell);
}

/* Does so for each one the marking reached. */
static void
bridge_weak_all(
	struct vm_visitor *visitor,
	int what)
{
	struct vm_heap *heap;
	struct vm_weak_entry *entries;
	size_t index;

	/* The list has all of them, some twice. */
	heap = visitor->heap;
	if (!heap->weak_lost) {
		entries = heap->weak.items;
		for (index = 0; index < heap->weak.count; index++)
			bridge_weak_one(visitor, entries[index].cell, entries[index].type, what);

		/* None is missing. */
		return;
	}

	/* What hands one over is a root or a fixed cell that is reached: each does it again. */
	heap->weak_walk = what;
	heap_roots_visit(visitor);
	heap_fixed_each(&heap->space, bridge_weak_fixed, visitor);
	heap->weak_walk = BRIDGE_WEAK_LIST;
	visitor->root = NULL;
}

/* Visits a fixed cell again, if it was reached, for what it hands over; context is the visitor. */
static void
bridge_weak_fixed(
	struct heap_space *space,
	struct vm_cell *cell,
	void *context)
{
	struct vm_visitor *visitor;
	int marked;

	/* A body hands over nothing, and its class has no such visit. */
	visitor = context;
	marked = heap_is_marked(space, cell);
	if (!marked || (cell->type->flags & (VM_CELL_NATIVE | VM_CELL_LEAF)) != 0U)
		return;

	/* What it refers to besides is marked already, or is visited when the walk is over. */
	visitor->owner = cell;
	cell->type->visit(visitor, cell);
}

/* Reports the visitor of the walk that runs: without one nothing is to be visited. */
static struct vm_visitor *
bridge_visitor(
	struct vm_heap *heap)
{
	/* A visit of a type is called by a walk alone. */
	assert(heap->space.visitor != NULL);
	return heap->space.visitor;
}

/* Ends the program at a cell that moved while a reference to it was visited by value. */
static void
bridge_by_value(
	const struct vm_cell *cell)
{
	/* The type says whose slot is missing. */
	fprintf(stderr, "browser: gc: a reference to a %s that moves was visited by value\n", cell->type->name);
	abort();
}

/*
 * Finds the live cell in heap containing the address word, or NULL when word
 * does not point into any allocated cell.  Used by host tests to inspect
 * whether a cell survived a collection.
 */
struct vm_cell *
vm_heap_find_cell(
	struct vm_heap *heap,
	uintptr_t word)
{
	struct heap_space *space;
	struct heap_chunk *chunk;
	struct heap_large *large;
	struct vm_cell *cell;
	struct bridge_find_state state;
	uintptr_t start;
	size_t bytes;

	if (heap == NULL || word == 0U)
		return NULL;
	space = &heap->space;

	/* Young nursery and active graduate half. */
	cell = bridge_find_between(space->young, space->head.nursery_next, word);
	if (cell != NULL)
		return cell;
	cell = bridge_find_between(space->graduate[space->graduate_used], space->graduate_end, word);
	if (cell != NULL)
		return cell;

	/* Tenured chunks. */
	for (chunk = space->chunks; chunk != NULL; chunk = chunk->next) {
		cell = bridge_find_between((unsigned char *)heap_chunk_first(chunk),
		    (unsigned char *)chunk + chunk->bytes, word);
		if (cell != NULL)
			return cell;
	}

	/* Large cells. */
	for (large = space->larges; large != NULL; large = large->next) {
		cell = heap_large_cell(large);
		start = (uintptr_t)cell;
		bytes = (size_t)cell->size * 8U;
		if (cell->type != NULL && word >= start && word - start < bytes)
			return cell;
	}

	/* Fixed cells. */
	state.word = word;
	state.found = NULL;
	heap_fixed_each(space, bridge_find_fixed, &state);
	return state.found;
}

/* Looks for a cell holding word inside a linear stretch of cells and free pieces. */
static struct vm_cell *
bridge_find_between(
	unsigned char *place,
	const unsigned char *end,
	uintptr_t word)
{
	struct vm_cell *cell;
	uintptr_t start;
	size_t bytes;

	if (place >= end || word < (uintptr_t)place || word >= (uintptr_t)end)
		return NULL;
	while (place < end) {
		cell = (struct vm_cell *)(void *)place;
		bytes = (size_t)cell->size * 8U;
		if (bytes == 0U)
			break;
		start = (uintptr_t)cell;
		if (word >= start && word - start < bytes)
			return cell->type != NULL ? cell : NULL;
		place += bytes;
	}
	return NULL;
}

/* Checks whether a fixed cell contains the target address; context is struct bridge_find_state *. */
static void
bridge_find_fixed(
	struct heap_space *space,
	struct vm_cell *cell,
	void *context)
{
	struct bridge_find_state *state;
	uintptr_t start;
	size_t bytes;

	(void)space;
	state = context;
	if (state->found != NULL || cell->type == NULL)
		return;
	start = (uintptr_t)cell;
	bytes = (size_t)cell->size * 8U;
	if (state->word >= start && state->word - start < bytes)
		state->found = cell;
}

#endif
