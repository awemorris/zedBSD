/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The collection of the young cells of the heap of vm/cell.h: a copy.
 *
 * The engine does not use this heap yet; its files are compiled and tested by
 * themselves (vm/cell.h).
 *
 * The young cells are in the nursery and in one of the two halves.  A copy
 * moves those that are reached into the other half, one after the other, or
 * among the tenured cells when they are old enough or the half is full.  All
 * that is left where the young cells were is dead, and none of it is looked
 * at: what a copy costs follows from the cells it moves, the roots and the
 * remember set.
 *
 * The place a cell was moved from says where it is now: its type is the new
 * address plus 1, which no type's address is.  A slot that refers to a stale
 * object is given the object in use, and the stale one is not moved.
 *
 * The cells moved into the half are visited in the order of their addresses,
 * up to where the next would go.  Those that were tenured are linked by their
 * old places, in the 8 bytes after the type.  So the copy takes no memory for
 * what is still to be visited, and nothing here calls itself.
 *
 * A cell that is not young and still refers to a young one after its visit
 * goes in the remember set again.  Memory for that list is all that a copy
 * may want and not get once it has begun, but for a list of ephemerons, which
 * it can do without (vm/heap-weak.c).  The next copy walks the heap instead
 * then (remember_all).
 */

#if VM_HEAP_NEW

#include "vm/heap-space.h"

#include <assert.h>
#include <stddef.h>
#include <string.h>

/* The places a list that a copy has emptied keeps; one with more goes back to the C library when few were used. */
#define COPY_LIST_KEPT		((size_t)4096U)

/* Forward declarations. */
static struct vm_cell *copy_find(const struct heap_space *space, struct vm_cell *cell, struct vm_cell **unmoved);
static void copy_remembered(struct vm_visitor *visitor);
static void copy_all_old(struct vm_visitor *visitor);
static void copy_fixed(struct heap_space *space, struct vm_cell *cell, void *context);
static void copy_owner(struct vm_visitor *visitor, struct vm_cell *cell);
static void copy_contents(struct vm_visitor *visitor, struct vm_cell *cell);
static void copy_parts(struct vm_visitor *visitor, struct vm_cell *cell);
static void copy_rest(struct vm_visitor *visitor, struct vm_cell *cell);
static struct vm_cell *copy_cell(struct heap_space *space, struct vm_cell *cell);
static struct vm_native *copy_owned(const struct vm_cell *cell);
static struct vm_cell *copy_promoted_next(struct heap_space *space);
static int copy_is_done(const struct heap_space *space, const struct vm_cell *cell);
static void copy_finish(struct heap_space *space);

/*
 * Copies the young cells that are reached, and empties the nursery.
 *
 * Returns 0, or ENOMEM when there may be too little memory for the cells that
 * have to be tenured: nothing was moved then.  Once it has begun it cannot
 * fail.
 */
int
heap_copy(
	struct heap_space *space)
{
	struct vm_visitor visitor;
	int stay;
	int error;

	/* A list of ephemerons that is there would be told of the cells that move. */
	assert(space->index == NULL);

	/* The chunks the copy may need are there before it moves anything. */
	error = heap_spare_fill(space, &stay);
	if (error != 0)
		return error;

	/* The mode that looks for lost addresses has the cells move again and again, and a tenured one does not. */
	space->to_stay = stay;
	if (space->modes.move != 0U)
		space->to_stay = 1;

	/* The half that is not in use is empty. */
	space->to_next = space->graduate[space->graduate_used ^ 1U];
	space->to_scan = space->to_next;
	space->to_end = space->to_next + space->config.graduate_bytes;
	space->promoted = NULL;

	/* Every slot is given to heap_copy_value, if its value is a young cell. */
	memset(&visitor, 0, sizeof(visitor));
	visitor.heap = (struct vm_heap *)(void *)space;
	visitor.phase = HEAP_PHASE_COPY;
	assert(space->visitor == NULL);
	space->visitor = &visitor;

	/* The slots outside the young cells, those of the cells that are not young first. */
	copy_remembered(&visitor);
	heap_roots_visit(&visitor);

	/* The slots of the cells that were moved, and what the ephemerons hold for them. */
	(void)heap_copy_drain(&visitor);
	heap_weak_copied(&visitor);
	assert(space->to_scan == space->to_next && space->promoted == NULL);
	assert(space->weak_tables == NULL && space->index == NULL);

	/* No visit comes after this one. */
	space->visitor = NULL;

	/* The bodies whose object was left behind, while the other half still tells which were not. */
	heap_native_settle(space, 1);

	/* Succeeded: the cells are where the slots say, and the rest is free. */
	copy_finish(space);
	return 0;
}

/*
 * Moves the young cell a slot refers to, unless it was moved before, and
 * writes its new address in the slot.
 *
 * The slot of a stale object gets what replaced it instead: the object in use,
 * or a stale one that is not young, whose own slot leads on.  Notes in the
 * visitor when the cell is young still.
 */
void
heap_copy_value(
	struct vm_visitor *visitor,
	vm_value *slot)
{
	struct heap_space *space;
	struct vm_cell *first;
	struct vm_cell *cell;
	struct vm_cell *made;
	int done;
	int young;

	/* A slot that is visited twice has the new address already. */
	space = heap_space_of(visitor->heap);
	first = vm_value_as_cell(*slot);
	done = copy_is_done(space, first);
	if (done) {
		visitor->young = 1;
		return;
	}

	/* The cell was moved, or is moved now, or does not move. */
	made = copy_find(space, first, &cell);
	if (made == NULL)
		made = copy_cell(space, cell);

	/* The next slot with this stale object finds the end in one step. */
	if (((uintptr_t)first->type & 1U) == 0U)
		first->type = (const struct vm_cell_type *)((uintptr_t)made + 1U);

	/* The slot refers to where the cell is now. */
	*slot = vm_value_cell(made);

	/* Who has the slot is remembered while the cell is young. */
	young = vm_cell_is_young(visitor->heap, made);
	if (young)
		visitor->young = 1;
}

/*
 * Tells whether the cell a value refers to has been reached by the copy that
 * runs, and stores in now the value that refers to it from here on; now is
 * VM_VALUE_EMPTY when it was not reached.
 *
 * It moves and visits nothing.  A cell that is not young counts as reached,
 * and so does a value that refers to no cell: both are stored as they are.
 *
 * It is asked only while a copy runs.  Before and after one, no young cell is
 * where that would have put it, and every one would be told to be dead.
 */
int
heap_copy_find(
	const struct heap_space *space,
	vm_value value,
	vm_value *now)
{
	struct vm_cell *cell;
	struct vm_cell *made;
	int young;
	int done;

	assert(space->to_next != NULL);

	/* A copy leaves everything else where it is. */
	*now = value;
	young = vm_value_is_young((const struct vm_heap *)(const void *)space, value);
	if (!young)
		return 1;

	/* The value may have been corrected already. */
	cell = vm_value_as_cell(value);
	done = copy_is_done(space, cell);
	if (done)
		return 1;

	/* It is where a slot of a cell that was visited would refer to. */
	made = copy_find(space, cell, &cell);
	if (made != NULL) {
		*now = vm_value_cell(made);
		return 1;
	}

	/* Nothing that was visited so far refers to it. */
	*now = VM_VALUE_EMPTY;
	return 0;
}

/*
 * Follows the objects that were replaced, from a young cell that is not in the
 * half the copy fills, to where a slot that refers to it has to lead.
 *
 * Returns the new place of a cell that was moved, or a cell that does not
 * move; or NULL, with the cell that was not moved so far in unmoved.
 */
static struct vm_cell *
copy_find(
	const struct heap_space *space,
	struct vm_cell *cell,
	struct vm_cell **unmoved)
{
	const struct vm_object_head *object;
	int young;
	int done;

	/* A replaced object leads to one that was made later, so that this ends. */
	for (;;) {
		/* The type is all there is to read of a cell that was moved. */
		*unmoved = cell;
		if (((uintptr_t)cell->type & 1U) != 0U)
			return (struct vm_cell *)((uintptr_t)cell->type - 1U);

		/* The object in use, or another cell. */
		if ((cell->gc & VM_GC_STALE) == 0U)
			return NULL;

		/* What replaced it is young too, or stays where it is. */
		object = (const struct vm_object_head *)(const void *)cell;
		cell = vm_value_as_cell(object->link.newer);
		young = vm_cell_is_young((const struct vm_heap *)(const void *)space, cell);
		if (!young)
			return cell;

		/* The half has no stale object, and nothing that a young one refers to is there before it is copied. */
		done = copy_is_done(space, cell);
		assert(!done);
		(void)done;
	}
}

/*
 * Visits the cells that were moved and not visited yet, and those that this
 * moves, until none is left.
 *
 * Returns 1 when there was one, or 0.
 */
int
heap_copy_drain(
	struct vm_visitor *visitor)
{
	struct heap_space *space;
	struct vm_cell *cell;
	int visited;

	/* The cells in the half first, which are read in the order they were written. */
	space = heap_space_of(visitor->heap);
	visited = 0;
	for (;;) {
		if (space->to_scan < space->to_next) {
			cell = (struct vm_cell *)(void *)space->to_scan;
			space->to_scan += (size_t)cell->size * 8U;
			visitor->owner = cell;
			copy_contents(visitor, cell);
			visited = 1;
			continue;
		}

		/* A tenured one that refers to a young cell has to be found by the next copy. */
		cell = copy_promoted_next(space);
		if (cell == NULL)
			break;

		/* It is visited like the others that are not young. */
		copy_owner(visitor, cell);
		visited = 1;
	}

	/* Every cell that was moved has been visited. */
	return visited;
}

/*
 * Visits the cells of the remember set, and begins it anew: those that still
 * refer to a young cell are in it again.
 */
static void
copy_remembered(
	struct vm_visitor *visitor)
{
	struct heap_space *space;
	struct heap_list before;
	size_t index;
	int all;

	/* The two lists change places, so that this one can be worked through while the other grows. */
	space = heap_space_of(visitor->heap);
	before = space->remembered;
	space->remembered = space->remembered_before;
	space->remembered_before = before;

	/* Whether the list lacks a cell is asked anew from here on, too, for a cell is listed only while none is missing. */
	all = space->remember_all;
	space->remember_all = 0;

	/* The list, or, when a cell is missing there, every cell with the bit. */
	if (all) {
		copy_all_old(visitor);
	} else {
		for (index = 0; index < before.count; index++)
			copy_owner(visitor, before.items[index]);
	}

	/* The list is empty for the next copy. */
	space->remembered_before.count = 0;

	/* One that was much longer than this one is now is not kept for that. */
	if (before.capacity > COPY_LIST_KEPT && space->remembered.count < before.capacity / 8U)
		heap_list_release(&space->remembered_before);
}

/*
 * Visits the cells with the REMEMBERED bit by a walk over all that are not
 * young.
 *
 * The cells that are tenured meanwhile have no bit: they are visited later,
 * and only then listed again.
 */
static void
copy_all_old(
	struct vm_visitor *visitor)
{
	struct heap_space *space;
	struct heap_chunk *chunk;
	struct heap_large *large;
	struct vm_cell *cell;
	unsigned char *place;

	/* The tenured cells of each chunk, between which are free places. */
	space = heap_space_of(visitor->heap);
	for (chunk = space->chunks; chunk != NULL; chunk = chunk->next) {
		place = (unsigned char *)heap_chunk_first(chunk);
		while (place < (unsigned char *)chunk + chunk->bytes) {
			cell = (struct vm_cell *)(void *)place;
			if (cell->type != NULL && (cell->gc & VM_GC_REMEMBERED) != 0U)
				copy_owner(visitor, cell);

			/* A free place that a cell was tenured in is shorter than it was, and the rest of it follows. */
			place += (size_t)cell->size * 8U;
		}
	}

	/* The large cells. */
	for (large = space->larges; large != NULL; large = large->next) {
		cell = heap_large_cell(large);
		if ((cell->gc & VM_GC_REMEMBERED) != 0U)
			copy_owner(visitor, cell);
	}

	/* The fixed ones. */
	heap_fixed_each(space, copy_fixed, visitor);
}

/* Visits a fixed cell, as a walk over all of them hands it over, if it has the REMEMBERED bit; context is the visitor. */
static void
copy_fixed(
	struct heap_space *space,
	struct vm_cell *cell,
	void *context)
{
	/* The other cells refer to no young one. */
	(void)space;
	if ((cell->gc & VM_GC_REMEMBERED) != 0U)
		copy_owner(context, cell);
}

/*
 * Visits a cell that is not young, and puts it in the remember set when it
 * refers to a young cell after that, and only then.
 */
static void
copy_owner(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_object_head *object;
	int marks;

	/* It is not remembered, unless the visit finds a young cell. */
	cell->gc &= ~VM_GC_REMEMBERED;
	visitor->owner = cell;
	visitor->young = 0;

	/*
	 * Of a stale object nothing is read but what replaced it, and what it
	 * still answers for: this is looked at first, for the marks of a
	 * large one tell nothing of either.  Of a large cell the marked parts
	 * are visited, and of another the whole.
	 */
	marks = heap_has_marks(cell);
	if ((cell->gc & VM_GC_STALE) != 0U) {
		object = (struct vm_object_head *)(void *)cell;
		vm_visit_value(visitor, &object->link.newer);
		if (cell->type->visit_stale != NULL)
			cell->type->visit_stale(visitor, cell);
	} else if (marks && cell->type->visit_range != NULL) {
		copy_parts(visitor, cell);
	} else {
		copy_contents(visitor, cell);
	}

	/* The next copy finds it by the set. */
	if (visitor->young)
		heap_remember_cell(heap_space_of(visitor->heap), cell);
}

/* Visits all slots of a cell that is not stale, and what goes with it; the visitor's owner is set. */
static void
copy_contents(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	const struct vm_cell_type *type;

	/* A shared body has its object besides the slots of its class, and nothing goes with it. */
	type = cell->type;
	if ((type->flags & VM_CELL_NATIVE) != 0U) {
		heap_native_visit(visitor, (struct vm_native *)(void *)cell);
		return;
	}

	/* There is none. */
	if ((type->flags & VM_CELL_LEAF) != 0U)
		return;

	/* The cell's own, and the others. */
	type->visit(visitor, cell);
	copy_rest(visitor, cell);
}

/* Visits the marked parts of a large cell, and what goes with it; a part keeps its mark while it refers to a young cell. */
static void
copy_parts(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct heap_large *large;
	size_t index;
	size_t bytes;
	size_t from;
	size_t to;
	int young;

	/* The slots that begin in each marked part. */
	large = heap_large_of(cell);
	bytes = (size_t)cell->size * 8U;
	young = 0;
	for (index = 0; index < large->mark_count; index++) {
		if (large->marks[index] == 0U)
			continue;

		/* The last part may be a shorter one. */
		from = index * HEAP_CARD;
		to = from + HEAP_CARD;
		if (to > bytes)
			to = bytes;

		/* What the visitor notes is of this part alone. */
		visitor->young = 0;
		cell->type->visit_range(visitor, cell, from, to);
		large->marks[index] = 0U;
		if (visitor->young) {
			large->marks[index] = 1U;
			young = 1;
		}
	}

	/* No mark tells of a store in the body, and the ephemerons are not looked for by the marks. */
	visitor->young = young;
	copy_rest(visitor, cell);
}

/* Visits the owned body of a cell, and has the ephemerons of a table looked at later. */
static void
copy_rest(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_native *native;

	/* An owned body goes with its object, under the name of that. */
	native = copy_owned(cell);
	if (native != NULL)
		heap_native_visit(visitor, native);

	/* The ephemerons of a table wait until it is known which keys live. */
	if (cell->type->weak != NULL)
		heap_weak_reached(heap_space_of(visitor->heap), cell);
}

/*
 * Moves a young cell that was not moved yet, and leaves its new address where
 * it was.
 *
 * The first copies of its life put it in the other half, as long as there is
 * room.  Then it is tenured, for which heap_copy has made sure of the memory.
 */
static struct vm_cell *
copy_cell(
	struct heap_space *space,
	struct vm_cell *cell)
{
	struct vm_native *native;
	struct vm_cell *made;
	size_t bytes;
	uint32_t size;
	uint32_t age;
	uint32_t gc;
	int tenured;

	/* How often it has been copied, with this time; the field says so up to the most it holds. */
	assert((cell->gc & (VM_GC_REMEMBERED | VM_GC_LARGE | VM_GC_FIXED | VM_GC_STALE)) == 0U);
	age = (cell->gc & VM_GC_AGE_MASK) >> VM_GC_AGE_SHIFT;
	if (age < VM_GC_AGE_MASK >> VM_GC_AGE_SHIFT)
		age++;

	/* The next place of the half, or one that is given back by a collection of the old cells alone. */
	bytes = (size_t)cell->size * 8U;
	if ((space->to_stay || age < space->config.tenure_age) && bytes <= (size_t)(space->to_end - space->to_next)) {
		tenured = 0;
		made = (struct vm_cell *)(void *)space->to_next;
		space->to_next += bytes;
		size = cell->size;
		gc = (cell->gc & ~VM_GC_AGE_MASK) | age << VM_GC_AGE_SHIFT;
		space->counts.copied_bytes += bytes;
	} else {
		/* The place may be 8 bytes longer than the cell, and says so in its header; the age has no use any more. */
		tenured = 1;
		made = heap_tenure_take(space, bytes, HEAP_TAKE_SPARE);
		size = made->size;
		gc = cell->gc & ~VM_GC_AGE_MASK;
		space->counts.promoted_bytes += bytes;
	}

	/* The mode that poisons may have done so with the place. */
	if (space->modes.poison != 0U)
		heap_unpoison(made, (size_t)size * 8U);

	/* The cell as it was, but for its header. */
	memcpy(made, cell, bytes);
	made->size = size;
	made->gc = gc;

	/* An owned body knows its object, which tells the settling of the bodies whether that lives. */
	native = copy_owned(made);
	if (native != NULL)
		native->object = vm_value_cell(made);

	/* Whoever comes to the old place finds the cell from here on. */
	cell->type = (const struct vm_cell_type *)((uintptr_t)made + 1U);

	/* So do the ephemerons that wait for it as their key, which know the old place. */
	if (space->index != NULL)
		heap_index_reached(space, cell);

	/* A cell in the half is found by its address; a tenured one by the chain of the old places, if it has slots. */
	if (tenured && (made->type->flags & VM_CELL_LEAF) == 0U) {
		memcpy((unsigned char *)cell + offsetof(struct vm_cell, size), &space->promoted, sizeof(space->promoted));
		space->promoted = cell;
	}

	/* The caller has it in a slot. */
	return made;
}

/* Reports the body that belongs to a cell, dies with it and is visited with it, or NULL. */
static struct vm_native *
copy_owned(
	const struct vm_cell *cell)
{
	const struct vm_object_head *object;
	const struct vm_native_class *class;
	struct vm_native *native;

	/* Only an object has a body, and the bit is the type's own in another cell. */
	if ((cell->type->flags & VM_CELL_OBJECT) == 0U || (cell->gc & VM_GC_NATIVE) == 0U)
		return NULL;

	/* The class of the body begins with the type of its cell. */
	object = (const struct vm_object_head *)(const void *)cell;
	native = object->body.native;
	class = (const struct vm_native_class *)(const void *)native->cell.type;
	if ((class->flags & VM_NATIVE_OWNED) != 0U)
		return native;

	/* A shared one is a cell by itself. */
	return NULL;
}

/* Takes a cell off the chain of those that were tenured and are not visited yet, or reports NULL. */
static struct vm_cell *
copy_promoted_next(
	struct heap_space *space)
{
	const struct vm_cell *cell;

	/* The chain is empty. */
	cell = space->promoted;
	if (cell == NULL)
		return NULL;

	/* The old place has the next one of the chain, and the new address of this. */
	memcpy(&space->promoted, (const unsigned char *)cell + offsetof(struct vm_cell, size), sizeof(space->promoted));
	return (struct vm_cell *)((uintptr_t)cell->type - 1U);
}

/* Tells whether an address is that of a cell this copy has put in the half. */
static int
copy_is_done(
	const struct heap_space *space,
	const struct vm_cell *cell)
{
	const unsigned char *half;
	const unsigned char *place;

	/* The cells there are those moved so far. */
	half = space->graduate[space->graduate_used ^ 1U];
	place = (const unsigned char *)cell;
	if (place >= half && place < space->to_next)
		return 1;

	/* It is one that is moved from where it is. */
	return 0;
}

/*
 * Empties the nursery and the half that was in use, and has the other half
 * take its place.
 */
static void
copy_finish(
	struct heap_space *space)
{
	unsigned char *half;

	/* A slot that was not corrected leads to a cell that is no longer one. */
	half = space->graduate[space->graduate_used];
	if (space->modes.poison != 0U) {
		heap_poison(space->young, (size_t)(space->head.nursery_next - space->young));
		heap_poison(half, (size_t)(space->graduate_end - half));
	}

	/* No cell was made since. */
	space->made_outside = 0;

	/* The next cell is made at the start of the nursery; how far it is open is the caller's. */
	space->head.nursery_next = space->young;
	space->graduate_used ^= 1U;
	space->graduate_end = space->to_next;

	/* No copy runs any more, which whoever asks about one is told by this. */
	space->to_next = NULL;
}

#endif
