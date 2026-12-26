/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bodies of the heap of vm/cell.h: the C state behind an object, which is
 * a fixed cell of a class (struct vm_native_class).
 *
 * The engine does not use this heap yet; its files are compiled and tested by
 * themselves (vm/cell.h).
 *
 * Nothing here collects.  A shared body refers to its object as to any value,
 * and either may outlive the other's use: it is freed when a marking has not
 * reached it.  The collector visits that reference itself (heap_native_visit),
 * so that no class can forget it.  An owned body dies with its object, which
 * alone refers to it.  Its own reference back is weak: whoever moves or
 * replaces the object corrects it.  So that the bodies of the many objects
 * that die young need not wait for a marking, the owned bodies whose object is
 * young are in a list, and after a copy those whose object was not copied are
 * finalized and freed (heap_native_settle).
 *
 * A store in an owned body is told of under the name of its object, which a
 * collection visits together with the body.  An owned body itself is never in
 * the remember set, so that it can be freed without a look at that.
 */

#include "vm/heap-space.h"

#include <assert.h>
#include <errno.h>

/* Forward declarations. */
static int native_list_room(struct heap_space *space, struct heap_list *list, size_t more);
static void native_always_settle(struct heap_space *space);
static const struct vm_native_class *native_class(const struct vm_native *native);
static int native_copied(const struct heap_space *space, vm_value object);

/*
 * Makes a body of bytes bytes without an object, all zero after the header.
 *
 * It never collects.  Returns NULL without memory.
 */
struct vm_native *
vm_native_new(
	struct vm_heap *heap,
	const struct vm_native_class *class,
	size_t bytes)
{
	struct heap_space *space;
	struct vm_native *native;
	int error;

	assert((class->cell.flags & VM_CELL_NATIVE) != 0U);
	assert(class->cell.weak == NULL);
	assert((class->cell.visit == NULL) == ((class->cell.flags & VM_CELL_LEAF) != 0U));
	assert(bytes >= sizeof(*native));

	/* The body is a fixed cell, whose type the class begins with. */
	native = vm_cell_new_fixed(heap, &class->cell, bytes);
	if (native == NULL)
		return NULL;

	/* No object shows it yet. */
	native->object = VM_VALUE_EMPTY;
	if ((class->flags & VM_NATIVE_ALWAYS) == 0U)
		return native;

	assert((class->flags & VM_NATIVE_OWNED) == 0U);

	/* A place in the list of those that every copy visits. */
	space = heap_space_of(heap);
	error = native_list_room(space, &space->always, 1U);
	if (error != 0) {
		/* Nothing of it is outside the heap yet that a finalize would have to free. */
		heap_fixed_give(space, &native->cell);
		space->counts.cells_refused++;
		heap_short_raise(space);
		return NULL;
	}

	/* Every copy visits it from here on, without a look at its type. */
	space->always.items[space->always.count] = native;
	space->always.count++;

	/* Succeeded: the caller fills it. */
	return native;
}

/*
 * Ties a body to the object that shows it, or to the one that replaces the
 * body's.
 *
 * It never collects and cannot fail.  Every tie of an owned body takes the
 * place that vm_native_room promised for it, whether the body needs one or
 * not.
 */
void
vm_native_tie(
	struct vm_heap *heap,
	struct vm_native *native,
	struct vm_cell *object)
{
	struct heap_space *space;
	const struct vm_native_class *class;
	struct vm_object_head *head;
	int young;

	assert((object->type->flags & VM_CELL_OBJECT) != 0U);
	assert((object->gc & VM_GC_STALE) == 0U);

	/* The object leads to the body; the older one it replaces does no longer once it is stale. */
	head = (struct vm_object_head *)(void *)object;
	head->body.native = native;
	object->gc |= VM_GC_NATIVE;

	/* A shared body keeps its object, by a store like any other: one of a class without slots is listed here for the first time. */
	class = native_class(native);
	if ((class->flags & VM_NATIVE_OWNED) == 0U) {
		vm_write(heap, native, &native->object, vm_value_cell(object));
		return;
	}

	/* An owned one only says which it is, and the promise is kept or not needed. */
	native->object = vm_value_cell(object);
	space = heap_space_of(heap);
	assert(space->owned_room != 0U);
	space->owned_room--;

	/* What was stored in the body before is told of here, under the name of an object that may have been tenured since it was made. */
	young = vm_cell_is_young(heap, object);
	if (!young) {
		heap_remember_cell(space, object);
		return;
	}

	/* It is freed after the copy that leaves the object behind; one that is listed for that stays where it is. */
	if ((native->cell.gc & VM_GC_OWNED_LISTED) != 0U)
		return;

	/* The place was promised. */
	assert(space->owned.count < space->owned.capacity);
	space->owned.items[space->owned.count] = native;
	space->owned.count++;
	native->cell.gc |= VM_GC_OWNED_LISTED;
}

/*
 * Makes room for one more owned body of a young object, for the vm_native_tie
 * that follows; it is called before the object is made, and for an owned body
 * alone.
 *
 * Returns 0, or ENOMEM.
 */
int
vm_native_room(
	struct vm_heap *heap)
{
	struct heap_space *space;
	int fail;
	int error;

	/* A test may have the call itself fail, whether the list has a place or not. */
	space = heap_space_of(heap);
	fail = heap_fail_now(space);

	/* The place comes besides those promised before. */
	error = ENOMEM;
	if (!fail)
		error = native_list_room(space, &space->owned, space->owned_room + 1U);

	/* A collection may free some memory at its next place. */
	if (error != 0) {
		heap_short_raise(space);
		return ENOMEM;
	}

	/* Succeeded: the place is promised. */
	space->owned_room++;
	return 0;
}

/*
 * Gives back a place of vm_native_room's, when what was to be tied could not
 * be made.
 */
void
vm_native_room_end(
	struct vm_heap *heap)
{
	struct heap_space *space;

	/* The list keeps its memory for the next one. */
	space = heap_space_of(heap);
	assert(space->owned_room != 0U);
	space->owned_room--;
}

/*
 * Reports the body of a value when it is an object's of a class, or of one
 * whose bodies begin with that class's; otherwise NULL.
 */
struct vm_native *
vm_native_of(
	vm_value value,
	const struct vm_native_class *class)
{
	const struct vm_native_class *each;
	struct vm_object_head *object;
	struct vm_native *native;
	int is_cell;

	/* The object in use has the body, not one it has replaced. */
	value = vm_cell_newest(value);
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return NULL;

	/* A cell of another type has no body, and the bit may mean something else there. */
	object = (struct vm_object_head *)(void *)vm_value_as_cell(value);
	if ((object->cell.type->flags & VM_CELL_OBJECT) == 0U)
		return NULL;

	/* Nor has an object whose field is a value. */
	if ((object->cell.gc & VM_GC_NATIVE) == 0U)
		return NULL;

	/* Looks for the class among those the body's begins with, its own first. */
	native = object->body.native;
	for (each = native_class(native); each != NULL; each = each->parent) {
		if (each == class)
			return native;
	}

	/* The body is of another class. */
	return NULL;
}

/*
 * Stores a value in a slot of a body, or of memory the body owns, and tells
 * the collector of it.
 */
void
vm_native_write(
	struct vm_heap *heap,
	struct vm_native *native,
	vm_value *slot,
	vm_value value)
{
	const struct vm_native_class *class;

	/* A shared body is an owner like any cell. */
	class = native_class(native);
	if ((class->flags & VM_NATIVE_OWNED) == 0U) {
		vm_write(heap, native, slot, value);
		return;
	}

	/* An owned one without an object is about to be tied, which has the next copy visit it. */
	if (native->object == VM_VALUE_EMPTY) {
		*slot = value;
		return;
	}

	/* The object stands for its body. */
	vm_write(heap, vm_value_as_cell(native->object), slot, value);
}

/*
 * Visits the slots of a body: its object, if it is a shared one, and those of
 * its class.  Both collections visit a body by this alone.
 *
 * An owned body is visited together with its object, which it does not keep.
 */
void
heap_native_visit(
	struct vm_visitor *visitor,
	struct vm_native *native)
{
	const struct vm_native_class *class;

	/* The object is no matter of the class, not even of one without slots. */
	class = native_class(native);
	if ((class->flags & VM_NATIVE_OWNED) == 0U)
		vm_visit_value(visitor, &native->object);

	/* The class's own. */
	if ((class->cell.flags & VM_CELL_LEAF) != 0U)
		return;

	/* It visits a body that is all zero, too. */
	class->cell.visit(visitor, &native->cell);
}

/*
 * Has the class of a dead body free what the body owns outside the heap.
 *
 * The bodies that die together are all finalized before the first is freed,
 * for one may read the C fields of another.
 */
void
heap_native_finalize(
	struct heap_space *space,
	struct vm_native *native)
{
	const struct vm_native_class *class;

	/* Many own nothing. */
	space->counts.finalized++;
	class = native_class(native);
	if (class->finalize == NULL)
		return;

	/* The class knows what it is. */
	class->finalize((struct vm_heap *)(void *)space, native);
}

/*
 * Corrects the lists of bodies: that of the owned ones whose object is young,
 * and after a marking that of the ones every copy visits.
 *
 * With copied it is called by a copy when no cell is copied any more, and
 * before the halves of the young region change places: the owned bodies whose
 * object was not copied are finalized and freed.  Without, it is called after
 * a marking and before any cell is freed, and takes the bodies off either list
 * that were not reached, which are freed with the other fixed cells.  Both
 * take off the owned ones whose object is tenured by now.
 */
void
heap_native_settle(
	struct heap_space *space,
	int copied)
{
	struct vm_native *native;
	void **items;
	size_t index;
	size_t kept;
	size_t dead;
	int young;
	int stays;

	/* A copy frees none of the bodies it visits whether they are reached or not. */
	if (!copied)
		native_always_settle(space);

	/* Those that stay move to the front of the list, and the dead ones to its end. */
	items = space->owned.items;
	kept = 0;
	dead = space->owned.count;
	index = 0;
	while (index < dead) {
		native = items[index];
		assert((native->cell.gc & VM_GC_REMEMBERED) == 0U);

		/* The bodies of tenured objects are looked at by the markings alone. */
		stays = 0;
		young = vm_value_is_young((struct vm_heap *)(void *)space, native->object);
		if (young) {
			if (copied)
				stays = native_copied(space, native->object);
			else
				stays = heap_is_marked(space, &native->cell);
		}

		/* A young object that was not copied is dead: what was at the end comes here, and is looked at next. */
		if (copied && young && !stays) {
			dead--;
			items[index] = items[dead];
			items[dead] = native;
			continue;
		}

		/* The list has it once more, or no longer. */
		if (stays) {
			items[kept] = native;
			kept++;
		} else {
			native->cell.gc &= ~VM_GC_OWNED_LISTED;
		}

		/* The place is free for one that stays. */
		index++;
	}

	/* What the dead ones own; each may still read the others. */
	for (index = dead; index < space->owned.count; index++)
		heap_native_finalize(space, items[index]);

	/* And then they themselves. */
	for (index = dead; index < space->owned.count; index++) {
		native = items[index];
		heap_fixed_give(space, &native->cell);
		space->counts.freed_fixed++;
	}

	/* The list has those that stay. */
	space->owned.count = kept;
}

/*
 * Makes room for more items in a list of bodies, for which what the heap has
 * and does not use is given up like for any memory.
 *
 * Returns 0, or ENOMEM: the list is as it was.
 */
static int
native_list_room(
	struct heap_space *space,
	struct heap_list *list,
	size_t more)
{
	size_t bytes;
	size_t kept;
	int error;
	int given;

	/* The list has room, or grows, as a rule. */
	error = heap_list_room(space, list, more);
	if (error == 0)
		return 0;

	/* All that is kept would not make room for a list of twice the size. */
	bytes = 2U * list->capacity * sizeof(*list->items);
	kept = heap_kept_bytes(space);
	if (bytes > kept)
		return ENOMEM;

	/* Asks again after each piece, until nothing is left to give up. */
	do {
		given = heap_kept_give(space, bytes);
		if (!given)
			return ENOMEM;

		/* What is still kept stays when there is room. */
		error = heap_list_room(space, list, more);
	} while (error != 0);

	/* Succeeded: the list has the places. */
	return 0;
}

/*
 * Takes the bodies a marking did not reach off the list of those that every
 * copy visits, before they are freed.
 */
static void
native_always_settle(
	struct heap_space *space)
{
	struct vm_native *native;
	size_t index;
	size_t kept;
	int marked;

	/* Those that were reached move to the front of the list. */
	kept = 0;
	for (index = 0; index < space->always.count; index++) {
		native = space->always.items[index];
		marked = heap_is_marked(space, &native->cell);
		if (marked) {
			space->always.items[kept] = native;
			kept++;
		}
	}

	/* The next copy visits these alone. */
	space->always.count = kept;
}

/* Reports the class of a body, which begins with the type of its cell. */
static const struct vm_native_class *
native_class(
	const struct vm_native *native)
{
	/* The type is the class's first field. */
	assert((native->cell.type->flags & VM_CELL_NATIVE) != 0U);
	return (const struct vm_native_class *)(const void *)native->cell.type;
}

/* Tells whether an object is among the cells that a copy which is about to end has put in the other half. */
static int
native_copied(
	const struct heap_space *space,
	vm_value object)
{
	const unsigned char *place;
	const unsigned char *half;

	/* The half that is not in use yet, up to the last cell there. */
	half = space->graduate[space->graduate_used ^ 1U];
	place = (const unsigned char *)vm_value_as_cell(object);
	if (place >= half && place < space->to_next)
		return 1;

	/* It is where it was before the copy, or tenured. */
	return 0;
}
