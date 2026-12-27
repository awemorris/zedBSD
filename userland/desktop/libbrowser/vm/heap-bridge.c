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
 * Visits what a cell with weak references holds, all of it as if it were held
 * strongly: the heap's own tables (struct vm_weak_table_type) are not used by
 * the cells that come here.
 */
void
vm_heap_add_weak(
	struct vm_heap *heap,
	struct vm_cell *cell,
	const struct vm_weak_type *type)
{
	/* This one visits every key and value the cell has, in their slots. */
	type->update(heap, cell);
}

/* Tells whether a collection reached a cell; only what drops the dead ones asks, which never runs. */
int
vm_heap_is_marked(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	(void)heap;
	(void)cell;

	/* It is held. */
	return 1;
}

/* Visits the value that a key keeps alive; only a round for the weak cells asks, which never runs. */
void
vm_heap_mark_ephemeron(
	struct vm_heap *heap,
	struct vm_cell *key,
	vm_value value)
{
	(void)heap;
	(void)key;
	(void)value;

	/* The table's slots are visited instead (vm_heap_add_weak). */
	assert(0);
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

/* Copies the young cells now, where that may be. */
void
vm_heap_minor_collect(
	struct vm_heap *heap)
{
	/* The end of a callback is such a place. */
	vm_heap_callback_end(heap);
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

#endif
