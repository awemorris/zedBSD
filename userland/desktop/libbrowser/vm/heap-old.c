/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The collection of all the cells of the heap of vm/cell.h: a marking, and a
 * sweep of the cells that are not young.
 *
 * The engine does not use this heap yet; its files are compiled and tested by
 * themselves (vm/cell.h).
 *
 * It begins with a copy, unless one was just made, after which few cells are
 * young.  Then every cell counts as not reached, by turning around what COLOR
 * and SCANNED mean, and the marking gives the cells it comes to the new
 * meaning.  A cell that has its color but is not visited yet waits on a stack.
 * Where the stack has no memory to grow, the cell waits where it is, and is
 * found again by a walk over the whole heap: a marking cannot fail, and nothing
 * here calls itself.
 *
 * A slot that refers to a stale object is given the object in use, so that no
 * stale object is marked, and the sweep frees them all.  The object in use may
 * be young where the stale one was not, and then the owner of the slot joins
 * the remember set, for it was the stale object that was in it.
 *
 * The fixed cells nothing reaches are freed only when the caller says that no
 * C function may still have the address of one.  Else they are marked after
 * all the others, with what they refer to, and counted.  An owned body is not
 * among them: it lives as long as its object, whatever the caller says.
 *
 * When the copy does not begin, for want of memory, the young cells are marked
 * where they are, and the dead ones among them stay until a copy.  The bytes
 * of those that were marked tell how much that copy can come to need.
 */

#if VM_HEAP_NEW

#include "vm/heap-space.h"
#include "base/os-time.h"

#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* Forward declarations. */
static void old_mark(struct vm_visitor *visitor, struct vm_cell *cell);
static void old_visit_all(struct vm_visitor *visitor);
static void old_weak(struct vm_visitor *visitor);
static void old_weak_end(struct vm_visitor *visitor);
static void old_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static void old_visit_native(struct vm_visitor *visitor, struct vm_native *native);
static void old_find(struct vm_visitor *visitor);
static void old_find_between(struct vm_visitor *visitor, unsigned char *place, const unsigned char *end);
static void old_find_one(struct vm_visitor *visitor, struct vm_cell *cell);
static void old_find_fixed(struct heap_space *space, struct vm_cell *cell, void *context);
static void old_hold(struct vm_visitor *visitor);
static void old_hold_fixed(struct heap_space *space, struct vm_cell *cell, void *context);
static void old_prune(struct heap_space *space);
static void old_sweep_chunks(struct heap_space *space);
static void old_sweep_chunk(struct heap_space *space, struct heap_chunk *chunk);
static void old_free_stretch(struct heap_space *space, unsigned char *first, size_t bytes);
static void old_sweep_larges(struct heap_space *space);
static void old_finalize_fixed(struct heap_space *space, struct vm_cell *cell, void *context);
static void old_free_fixed(struct heap_space *space, struct vm_cell *cell, void *context);
static void old_stack_shrink(struct heap_space *space);

/*
 * Collects all the cells: frees those that nothing reaches, but for the dead
 * young ones that no copy left behind.
 *
 * release: whether the fixed cells among them may be freed; else they are kept
 * with all they refer to, except for the owned bodies.  When the copy at the
 * beginning did not begin, young_live and young_counted are set for the next.
 * It cannot fail.
 */
void
heap_old(
	struct heap_space *space,
	int release)
{
	struct vm_visitor visitor;
	uint64_t began;
	uint64_t took;
	int error;
	int worth;

	assert(space->weak_tables == NULL);

	/* Few cells are young after a copy, which may just have been made; without one they are marked where they are. */
	error = 0;
	if (!space->just_copied)
		error = heap_copy(space);
	space->just_copied = 0;

	/* No cell counts as reached or visited from here on, and no young one is counted. */
	space->head.color ^= VM_GC_COLOR | VM_GC_SCANNED;
	space->young_live = 0;
	assert(space->stack.count == 0U && !space->stack_overflowed);

	/* Every slot is given to heap_mark_value, if its value is a cell, and every fixed cell to heap_mark_fixed. */
	memset(&visitor, 0, sizeof(visitor));
	visitor.heap = (struct vm_heap *)(void *)space;
	visitor.phase = HEAP_PHASE_MARK;
	assert(space->visitor == NULL);
	space->visitor = &visitor;

	/* What the roots reach, and what is held weakly for that. */
	heap_roots_visit(&visitor);
	heap_mark_drain(&visitor);
	began = wb_os_monotonic_ns();
	old_weak(&visitor);
	took = wb_os_monotonic_ns() - began;

	/* The fixed cells that may still be used, with what they reach. */
	space->counts.held_count = 0;
	space->counts.held_bytes = 0;
	space->held_reached = 0;
	space->holding = 0;
	if (!release)
		old_hold(&visitor);

	/* What was held weakly and is dead goes, while the dead can still be asked. */
	began = wb_os_monotonic_ns();
	old_weak_end(&visitor);
	heap_weak_settle(space);
	assert(space->stack.count == 0U && !space->stack_overflowed);
	assert(space->weak_tables == NULL);

	/* The longest that it took, without what the kept cells hold. */
	took += wb_os_monotonic_ns() - began;
	if (took > space->counts.weak_most)
		space->counts.weak_most = took;

	/* The stack is not needed until the next one. */
	old_stack_shrink(space);

	/* A copy that comes right after this one comes to the marked cells alone. */
	if (error != 0)
		space->young_counted = 1;

	/* No list has a cell that is about to be freed. */
	old_prune(space);
	heap_native_settle(space, 0);

	/* The bodies are finalized before the first is freed, for one may read the C fields of another. */
	heap_quarantine_turn(space);
	heap_fixed_each(space, old_finalize_fixed, NULL);

	/* The cells nothing reached. */
	heap_fixed_each(space, old_free_fixed, NULL);
	old_sweep_larges(space);
	old_sweep_chunks(space);

	/* All that was asked for is done. */
	if (release) {
		heap_due_clear(space, HEAP_DUE_FOLLOW | HEAP_DUE_SIZE | HEAP_DUE_SHORT | HEAP_DUE_BODY);
		return;
	}

	/* The fixed cells were not freed: who asked for that waits on, and so does the heap when it kept many. */
	heap_due_clear(space, HEAP_DUE_FOLLOW | HEAP_DUE_SIZE | HEAP_DUE_SHORT);
	worth = heap_held_worth(space);
	if (worth)
		heap_due_raise(space, HEAP_DUE_BODY);
}

/*
 * Marks the cell a slot refers to; the slot of a stale object is given the
 * object in use, which is marked instead.
 */
void
heap_mark_value(
	struct vm_visitor *visitor,
	vm_value *slot)
{
	vm_value value;
	int young;

	/* The stale object dies, and with it what had the next copy find a young object in use: that is the owner's from here on. */
	value = vm_cell_newest(*slot);
	if (value != *slot) {
		*slot = value;
		young = vm_value_is_young(visitor->heap, value);
		if (young && visitor->owner != NULL) {
			young = vm_cell_is_young(visitor->heap, visitor->owner);
			if (!young)
				vm_heap_remember(visitor->heap, visitor->owner, slot);
		}
	}

	/* The cell in use. */
	old_mark(visitor, vm_value_as_cell(value));
}

/*
 * Marks a fixed cell by its address.
 */
void
heap_mark_fixed(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	assert((cell->gc & VM_GC_FIXED) != 0U);

	/* It is no stale object, and no slot has to be corrected. */
	old_mark(visitor, cell);
}

/*
 * Visits the cells that were marked and not visited yet, and those that this
 * marks, until none is left.
 */
void
heap_mark_drain(
	struct vm_visitor *visitor)
{
	struct heap_space *space;

	/* Those on the stack, and then those that found no place there, for as long as there are any. */
	space = heap_space_of(visitor->heap);
	old_visit_all(visitor);
	while (space->stack_overflowed) {
		/* Each walk visits at least one cell if any still waits, and a cell is visited once, so that this ends whatever memory there is. */
		space->stack_overflowed = 0;
		old_find(visitor);
	}
}

/* Marks a cell that is not stale, unless it was reached before, and has it visited later. */
static void
old_mark(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct heap_space *space;
	unsigned flags;
	int marked;
	int young;
	int error;

	assert(cell->type != NULL);
	assert((cell->gc & VM_GC_STALE) == 0U);

	/* It was reached, or is never freed and refers to such cells alone. */
	space = heap_space_of(visitor->heap);
	marked = heap_is_marked(space, cell);
	if (marked)
		return;

	/* The color is the heap's from here on. */
	cell->gc ^= VM_GC_COLOR;

	/* What a copy may have to move is counted here, for a dead young cell cannot be told from a reached one by its color later. */
	young = vm_cell_is_young(visitor->heap, cell);
	if (young) {
		space->young_live += (size_t)cell->size * 8U;
	} else if (space->holding) {
		/* Non-young cells reached only through unreached fixed cells are tracked so they still trigger deferred body collection. */
		space->held_reached += (size_t)cell->size * 8U;
		if ((cell->type->flags & VM_CELL_NATIVE) != 0U) {
			const struct vm_native_class *cls;

			cls = (const struct vm_native_class *)(const void *)cell->type;
			if (cls->external != NULL)
				space->held_reached += cls->external((const struct vm_native *)(const void *)cell);
		}
	}

	/* The ephemerons that wait for it as their key have it from here on. */
	if (space->index != NULL)
		heap_index_reached(space, cell);

	/* A cell that refers to nothing needs no visit; a body without slots of its own still has an object. */
	flags = cell->type->flags;
	if ((flags & VM_CELL_LEAF) != 0U && (flags & VM_CELL_NATIVE) == 0U) {
		cell->gc ^= VM_GC_SCANNED;
		return;
	}

	/* Without a place on the stack it is found by its two bits. */
	error = heap_list_push(space, &space->stack, cell);
	if (error != 0)
		space->stack_overflowed = 1;
}

/*
 * Marks what the ephemerons, and the cells of the user that hold others weakly,
 * hold for what was reached, when all that was marked has been visited; nothing
 * is left to visit afterwards.
 */
static void
old_weak(
	struct vm_visitor *visitor)
{
	struct heap_space *space;
	int any;

	/* What one of the two has marked may be what the other waits for. */
	space = heap_space_of(visitor->heap);
	do {
		heap_mark_drain(visitor);
		heap_weak_marked(visitor);

		/* Most programs have no such cells. */
		any = 0;
		if (space->hooks.weak != NULL) {
			visitor->owner = NULL;
			any = space->hooks.weak(visitor, space->hooks.context);
			space->counts.weak_asked++;
		}
	} while (any);

	/* It says of all that it marked that it did. */
	assert(space->stack.count == 0U && !space->stack_overflowed);
}

/* Has the user drop what it held weakly and nothing reached; no visit comes after this. */
static void
old_weak_end(
	struct vm_visitor *visitor)
{
	struct heap_space *space;

	/* It visits the slots of what is left, all of which is marked. */
	space = heap_space_of(visitor->heap);
	if (space->hooks.weak_end != NULL) {
		visitor->owner = NULL;
		space->hooks.weak_end(visitor, space->hooks.context);
	}

	/* The walk is over. */
	space->visitor = NULL;
}

/* Visits the cells on the stack, and those that are put there meanwhile. */
static void
old_visit_all(
	struct vm_visitor *visitor)
{
	struct heap_space *space;

	/* The one that came last is taken first, which keeps the stack short. */
	space = heap_space_of(visitor->heap);
	while (space->stack.count != 0U) {
		space->stack.count--;
		old_visit(visitor, space->stack.items[space->stack.count]);
	}
}

/* Marks what a marked cell refers to; it comes here once. */
static void
old_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	const struct vm_cell_type *type;
	struct heap_space *space;
	struct vm_object_head *object;

	/* No walk for what found no place on the stack comes to it any more. */
	space = heap_space_of(visitor->heap);
	assert(((cell->gc ^ space->head.color) & (VM_GC_COLOR | VM_GC_SCANNED)) == VM_GC_SCANNED);
	cell->gc ^= VM_GC_SCANNED;

	/* The collector knows more of a body than its class does. */
	type = cell->type;
	if ((type->flags & VM_CELL_NATIVE) != 0U) {
		old_visit_native(visitor, (struct vm_native *)(void *)cell);
		return;
	}

	/* The cell's own slots. */
	visitor->owner = cell;
	type->visit(visitor, cell);

	/* The body of an object, which the visit of its type need not name; the bit is the type's own in another cell. */
	if ((type->flags & VM_CELL_OBJECT) != 0U && (cell->gc & VM_GC_NATIVE) != 0U) {
		object = (struct vm_object_head *)(void *)cell;
		old_mark(visitor, &object->body.native->cell);
	}

	/* The ephemerons of a table wait until it is known which keys live. */
	if (type->weak != NULL)
		heap_weak_reached(space, cell);
}

/* Marks what a body refers to. */
static void
old_visit_native(
	struct vm_visitor *visitor,
	struct vm_native *native)
{
	const struct vm_native_class *class;
	struct vm_cell *object;

	/* A shared body is an owner like any cell. */
	visitor->owner = &native->cell;

	/*
	 * The object of an owned one is told of its stores.  It is what led
	 * here; where it is not, somebody else has the address of the body,
	 * which is an error, for a copy frees the body with a young object
	 * all the same.  The object is marked then, too, so that the body
	 * does not outlive it with the address of a freed cell.
	 */
	class = (const struct vm_native_class *)(const void *)native->cell.type;
	if ((class->flags & VM_NATIVE_OWNED) != 0U) {
		object = NULL;
		if (native->object != VM_VALUE_EMPTY) {
			object = vm_value_as_cell(native->object);
			old_mark(visitor, object);
		}

		/* One without an object is in no set, and its slots are looked at again when it is tied. */
		visitor->owner = object;
	}

	/* The object of a shared body, and the slots of the class. */
	heap_native_visit(visitor, native);
}

/*
 * Visits the marked cells that found no place on the stack, by a walk over all
 * the cells, and what they lead to.  A cell that finds no place meanwhile, and
 * that the walk has passed already, is one for the next.
 */
static void
old_find(
	struct vm_visitor *visitor)
{
	struct heap_space *space;
	struct heap_chunk *chunk;
	struct heap_large *large;

	/* The young cells, when they are marked where they are: those in the nursery, and those in the half in use. */
	space = heap_space_of(visitor->heap);
	old_find_between(visitor, space->young, space->head.nursery_next);
	old_find_between(visitor, space->graduate[space->graduate_used], space->graduate_end);

	/* The tenured cells of each chunk. */
	for (chunk = space->chunks; chunk != NULL; chunk = chunk->next)
		old_find_between(visitor, (unsigned char *)heap_chunk_first(chunk), (unsigned char *)chunk + chunk->bytes);

	/* The large cells. */
	for (large = space->larges; large != NULL; large = large->next)
		old_find_one(visitor, heap_large_cell(large));

	/* The fixed ones. */
	heap_fixed_each(space, old_find_fixed, visitor);
}

/* Looks for such cells in a stretch of memory that is full of cells and free places. */
static void
old_find_between(
	struct vm_visitor *visitor,
	unsigned char *place,
	const unsigned char *end)
{
	struct vm_cell *cell;

	/* Each says where the next one begins, which no visit changes. */
	while (place < end) {
		cell = (struct vm_cell *)(void *)place;
		old_find_one(visitor, cell);
		place += (size_t)cell->size * 8U;
	}
}

/* Visits a cell, with what it leads to, if it is marked and was not visited yet. */
static void
old_find_one(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct heap_space *space;

	/* One of the two bits is the heap's and the other is not; a free place has neither bit, and in every other cell they agree. */
	space = heap_space_of(visitor->heap);
	if (((cell->gc ^ space->head.color) & (VM_GC_COLOR | VM_GC_SCANNED)) != VM_GC_SCANNED)
		return;

	/* The stack is empty again before the walk goes on, and has all its places for the next. */
	old_visit(visitor, cell);
	old_visit_all(visitor);
}

/* Looks at a fixed cell, as a walk over all of them hands it over; context is the visitor. */
static void
old_find_fixed(
	struct heap_space *space,
	struct vm_cell *cell,
	void *context)
{
	/* The visitor knows the heap. */
	(void)space;
	old_find_one(context, cell);
}

/*
 * Keeps the fixed cells that nothing reached, with all they refer to, for a C
 * function may have the address of any of them; and counts them, for they are
 * what the collection would have freed.
 */
static void
old_hold(
	struct vm_visitor *visitor)
{
	struct heap_space *space;

	/* All of them are counted before the first is visited, so that one is counted whether another refers to it or not. */
	space = heap_space_of(visitor->heap);
	heap_fixed_each(space, old_hold_fixed, visitor);

	/* The most there were at any collection. */
	if (space->counts.held_bytes > space->counts.held_most)
		space->counts.held_most = space->counts.held_bytes;

	/* What they reach, and what is held weakly for that. */
	space->holding = 1;
	old_weak(visitor);
	space->holding = 0;
}

/* Marks and counts a fixed cell that nothing reached, but for an owned body, which dies with its object; context is the visitor. */
static void
old_hold_fixed(
	struct heap_space *space,
	struct vm_cell *cell,
	void *context)
{
	const struct vm_native_class *class;
	int marked;

	/* It is in use, or is never freed. */
	marked = heap_is_marked(space, cell);
	if (marked)
		return;

	/* Whoever uses an owned body keeps its object, and what a body has outside the heap goes with it. */
	if ((cell->type->flags & VM_CELL_NATIVE) != 0U) {
		class = (const struct vm_native_class *)(const void *)cell->type;
		if ((class->flags & VM_NATIVE_OWNED) != 0U)
			return;

		/* The class knows how much that is. */
		if (class->external != NULL)
			space->counts.held_bytes += class->external((const struct vm_native *)(const void *)cell);
	}

	/* The cell itself, which is visited later. */
	space->counts.held_count++;
	space->counts.held_bytes += (size_t)cell->size * 8U;
	old_mark(context, cell);
}

/*
 * Takes the cells that are about to be freed off the remember set.
 * With remember_all the next copy does not read the list, but no address in it
 * is to lead to a freed cell at any time.
 */
static void
old_prune(
	struct heap_space *space)
{
	struct vm_cell *cell;
	size_t index;
	size_t kept;
	int marked;

	/* Those that were reached move to the front of the list. */
	kept = 0;
	for (index = 0; index < space->remembered.count; index++) {
		cell = space->remembered.items[index];
		marked = heap_is_marked(space, cell);
		if (marked) {
			space->remembered.items[kept] = cell;
			kept++;
		} else {
			cell->gc &= ~VM_GC_REMEMBERED;
		}
	}

	/* The next copy visits these alone. */
	space->remembered.count = kept;
}

/* Has the class of a dead body free what the body owns; the cell itself waits until all of them had their turn. */
static void
old_finalize_fixed(
	struct heap_space *space,
	struct vm_cell *cell,
	void *context)
{
	int marked;

	/* A cell in use keeps what it has. */
	(void)context;
	marked = heap_is_marked(space, cell);
	if (marked)
		return;

	/* A body, or another fixed cell whose type frees something. */
	if ((cell->type->flags & VM_CELL_NATIVE) != 0U) {
		heap_native_finalize(space, (struct vm_native *)(void *)cell);
	} else if (cell->type->finalize != NULL) {
		cell->type->finalize((struct vm_heap *)(void *)space, cell);
	}
}

/* Frees a dead fixed cell. */
static void
old_free_fixed(
	struct heap_space *space,
	struct vm_cell *cell,
	void *context)
{
	int marked;

	/* It is in use, or is never freed. */
	(void)context;
	marked = heap_is_marked(space, cell);
	if (marked)
		return;

	/* The place is free, or waits. */
	heap_fixed_give(space, cell);
	space->counts.freed_fixed++;
}

/* Frees the dead large cells. */
static void
old_sweep_larges(
	struct heap_space *space)
{
	struct heap_large *large;
	struct heap_large *next;
	int marked;

	/* One that is freed takes its link along. */
	for (large = space->larges; large != NULL; large = next) {
		next = large->next;
		marked = heap_is_marked(space, heap_large_cell(large));
		if (!marked)
			heap_large_give(space, large);
	}
}

/* Has the places of the dead tenured cells used again, and gives up the chunks that have no other. */
static void
old_sweep_chunks(
	struct heap_space *space)
{
	struct heap_chunk *chunk;

	/* Every free place is listed anew, and the bytes in use are counted anew. */
	heap_pieces_reset(space);
	space->tenure_used = 0;
	for (chunk = space->chunks; chunk != NULL; chunk = chunk->next)
		old_sweep_chunk(space, chunk);

	/* An empty chunk has no place on a list. */
	heap_chunks_trim(space);
}

/*
 * Counts what is in use of a chunk, and gives each stretch of dead cells and
 * free places between two cells in use as one place.
 */
static void
old_sweep_chunk(
	struct heap_space *space,
	struct heap_chunk *chunk)
{
	struct vm_cell *cell;
	unsigned char *place;
	unsigned char *end;
	unsigned char *dead;
	size_t bytes;
	int marked;

	/* dead is where the stretch began that the walk is in. */
	dead = NULL;
	chunk->live = 0;
	place = (unsigned char *)heap_chunk_first(chunk);
	end = (unsigned char *)chunk + chunk->bytes;
	while (place < end) {
		cell = (struct vm_cell *)(void *)place;
		bytes = (size_t)cell->size * 8U;
		marked = 0;
		if (cell->type != NULL)
			marked = heap_is_marked(space, cell);

		/* A cell in use ends a stretch; anything else is in one. */
		if (marked) {
			chunk->live += bytes;
			if (dead != NULL) {
				old_free_stretch(space, dead, (size_t)(place - dead));
				dead = NULL;
			}
		} else if (dead == NULL) {
			dead = place;
		}

		/* The header of a cell that is in a stretch is not written before the walk is past it. */
		place += bytes;
	}

	/* The last one ends with the chunk; heap_chunks_trim finds a use for a chunk that is nothing else. */
	if (dead != NULL && chunk->live != 0U)
		old_free_stretch(space, dead, (size_t)(end - dead));

	/* The bytes in use of all chunks. */
	space->tenure_used += chunk->live;
}

/* Makes a stretch of dead cells and free places one free place. */
static void
old_free_stretch(
	struct heap_space *space,
	unsigned char *first,
	size_t bytes)
{
	/* The next cells are made there. */
	heap_piece_give(space, first, bytes);

	/* A slot that was not visited leads to a cell that is no longer one; the lists need the first bytes. */
	if (space->modes.poison != 0U && bytes > sizeof(struct heap_piece))
		heap_poison(first + sizeof(struct heap_piece), bytes - sizeof(struct heap_piece));
}

/*
 * Gives back most of the memory of a stack that has grown long.  A part stays,
 * for a marking without any looks for almost every cell by a walk.
 */
static void
old_stack_shrink(
	struct heap_space *space)
{
	void **items;

	/* Most markings need no more than this. */
	if (space->stack.capacity <= HEAP_STACK_KEPT)
		return;

	/* The library may keep it as it is. */
	items = realloc(space->stack.items, HEAP_STACK_KEPT * sizeof(*items));
	if (items == NULL)
		return;

	/* The stack is empty, and has fewer places. */
	space->stack.items = items;
	space->stack.capacity = HEAP_STACK_KEPT;
}

#endif
