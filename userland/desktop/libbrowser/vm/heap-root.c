/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a collection of the heap of vm/cell.h begins from: the slots C code
 * tells it of, the functions that visit a structure's slots, and the
 * remember set.
 *
 * The engine does not use this heap yet; its files are compiled and tested by
 * themselves (vm/cell.h).
 *
 * The pins of the running functions are one table, a stack that grows and
 * shrinks as functions are entered and left.  Its address space is reserved
 * with the heap, so that it never moves, and its memory is committed as the
 * stack first gets that high.  An entry is the address of the first of count
 * slots, or, for an array that may grow and move, the address of the record
 * that says where the array and its count are (struct vm_pin_vector) or of
 * the vector itself (struct wb_vector).  The stack of the C functions is not
 * looked at: a cell that only a variable without a pin refers to is dead.
 *
 * A pin cannot fail: a caller has no way out that would not hold the value
 * unknown to the collector.  A table that cannot grow ends the program.  So
 * that a want of memory does not come to that, the allocations that go the
 * long way, which may fail, have it grow while half of it is free
 * (heap_pins_ready).
 *
 * The remember set is a list of the cells that are not young and may refer to
 * young ones, each once, which its REMEMBERED bit says.  Entering it cannot
 * fail either: without memory for the list, remember_all has the next copy
 * look at every cell that is not young for the bit.
 */

#if VM_HEAP_NEW

#include "vm/heap-space.h"
#include "base/os-system.h"

#include <assert.h>
int m3_knob(int which);
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most entries of the table of pins, and how many are committed with the heap. */
#define ROOT_PINS_MAX		((size_t)1024U * 1024U)
#define ROOT_PINS_FIRST		((size_t)16384U)

/* The bytes after the last entry that are never committed: a page of any system. */
#define ROOT_PINS_GUARD		((size_t)64U * 1024U)

/* The address space of a heap's table. */
#define ROOT_PINS_BYTES		(ROOT_PINS_MAX * sizeof(struct vm_pin_entry) + ROOT_PINS_GUARD)

/* The counts of the entries whose address is that of a struct vm_pin_vector, and of a struct wb_vector of values. */
#define ROOT_PINS_VECTOR	((size_t)-1)
#define ROOT_PINS_WB_VECTOR	((size_t)-2)

/* The places a list has when it first takes memory. */
#define ROOT_LIST_FIRST		((size_t)64U)

/* The table is committed first, and then doubled until it is whole; each part is whole pages. */
_Static_assert(ROOT_PINS_MAX % ROOT_PINS_FIRST == 0U, "the table grows to its whole size");
_Static_assert(ROOT_PINS_FIRST * sizeof(struct vm_pin_entry) % 4096U == 0U, "what is committed first is whole pages");
_Static_assert(ROOT_PINS_BYTES > ROOT_PINS_MAX * sizeof(struct vm_pin_entry), "a page after the table is never committed");

/* One function that visits the slots of a structure (vm_root_add), called with its context by the collections. */
struct heap_root {
	vm_root_visit visit;
	void *context;
	unsigned flags;
};

/* The undefined value in a slot that is never written, as an argument for a parameter that takes a slot. */
const vm_value vm_undefined_slot = VM_VALUE_UNDEFINED;

/* The null value in a slot that is never written, for the same use. */
const vm_value vm_null_slot = VM_VALUE_NULL;

/* Forward declarations. */
static void root_visit_pins(struct vm_visitor *visitor);
static void root_visit_always(struct vm_visitor *visitor);
static void root_mark_part(struct vm_cell *cell, const vm_value *slot);
static int root_is_kept(const struct vm_visitor *visitor, const struct vm_cell *cell);

/*
 * Makes the table of a new heap's pins.  The lists take their memory when
 * they are first used.
 *
 * Returns 0, or ENOMEM (heap_root_destroy may be called all the same).
 */
int
heap_root_create(
	struct heap_space *space)
{
	void *memory;
	int fail;
	int error;

	/* The functions of vm_root_add. */
	wb_vector_init(&space->roots, sizeof(struct heap_root));

	/* A request a test has fail does not reach the system. */
	fail = heap_fail_now(space);
	if (fail)
		return ENOMEM;

	/* Reserves the whole table, so that an entry never moves. */
	memory = NULL;
	error = wb_os_reserve(ROOT_PINS_BYTES, &memory);
	if (error != 0)
		return ENOMEM;

	/* The table is the heap's from here on, whatever follows. */
	space->head.pins = memory;

	/* The memory is a request of its own. */
	fail = heap_fail_now(space);
	if (fail)
		return ENOMEM;

	/* The first entries can be written from the start. */
	error = wb_os_commit(memory, 0, ROOT_PINS_FIRST * sizeof(struct vm_pin_entry));
	if (error != 0)
		return ENOMEM;

	/* The table is empty and ready. */
	space->head.pin_committed = ROOT_PINS_FIRST;

	/* A marking has some places on its stack from the start: without them it would look for cells by walks over all of them, again and again. */
	error = heap_list_room(space, &space->stack, HEAP_STACK_KEPT);
	if (error != 0)
		return error;

	/* Succeeded: the heap has its table and its stack. */
	return 0;
}

/*
 * Frees the table of a heap's pins and every list of the heap, of a heap
 * whose creation failed too, and of one that is all zero.
 *
 * What the lists refer to is not looked at: the cells may be gone.
 */
void
heap_root_destroy(
	struct heap_space *space)
{
	/* The roots, and the table's address space with what was committed of it. */
	heap_list_release(&space->globals);
	wb_vector_release(&space->roots);
	wb_os_release(space->head.pins, ROOT_PINS_BYTES);
	space->head.pins = NULL;
	space->head.pin_count = 0;
	space->head.pin_committed = 0;

	/* The remember set, which is empty again. */
	heap_list_release(&space->remembered);
	heap_list_release(&space->remembered_before);
	space->remember_all = 0;

	/* The lists of the other files, which none of them frees. */
	heap_list_release(&space->weaks);
	space->weak_young = 0;
	heap_list_release(&space->owned);
	space->owned_room = 0;
	heap_list_release(&space->always);
	heap_list_release(&space->stack);
	heap_list_release(&space->quarantine);
}

/*
 * Visits every root: the pins of the running functions, the long-lived
 * slots, the structures that visit their own, and what the heap's user
 * visits.
 *
 * A copy also visits the bodies of the list always, for no store in one is
 * told of; it leaves out the functions that visit fixed cells alone.
 */
void
heap_roots_visit(
	struct vm_visitor *visitor)
{
	struct heap_space *space;
	const struct heap_root *roots;
	size_t index;

	/* No cell has the slots visited here. */
	space = heap_space_of(visitor->heap);
	visitor->owner = NULL;

	/* The highest the stack of pins was at any collection. */
	if (space->head.pin_count > space->pin_peak)
		space->pin_peak = space->head.pin_count;

	/* The pins of the running functions. */
	visitor->root = "a pin";
	root_visit_pins(visitor);

	/* The slots that live long. */
	visitor->root = "a global slot";
	for (index = 0; index < space->globals.count; index++)
		vm_visit_value(visitor, space->globals.items[index]);

	/* The structures that visit their own slots; a copy moves none of the fixed cells. */
	visitor->root = "a root function";
	roots = space->roots.items;
	for (index = 0; index < space->roots.count; index++) {
		if (visitor->phase == HEAP_PHASE_COPY && (roots[index].flags & VM_ROOT_FIXED_ONLY) != 0U)
			continue;

		/* The function reads its structure. */
		visitor->root_flags = roots[index].flags;
		roots[index].visit(visitor, roots[index].context);
	}

	/* The roots the heap knows no table of. */
	visitor->root = "the user's roots";
	visitor->root_flags = 0;
	if (space->hooks.roots != NULL)
		space->hooks.roots(visitor, space->hooks.context);

	/* The bodies whose stores are not told of. */
	if (visitor->phase == HEAP_PHASE_COPY)
		root_visit_always(visitor);
}

/*
 * Visits one slot, as the walk the visitor is of has it: a number or a
 * constant is passed over.
 */
void
vm_visit_value(
	struct vm_visitor *visitor,
	vm_value *slot)
{
	int young;
	int is_cell;

	/* Only a cell is copied, marked or checked. */
	is_cell = vm_value_is_cell(*slot);
	if (!is_cell)
		return;

	/* What the walk does with it. */
	switch (visitor->phase) {
	case HEAP_PHASE_COPY:
		/* The cells that are not young stay where they are. */
		young = vm_value_is_young(visitor->heap, *slot);
		if (young)
			heap_copy_value(visitor, slot);

		/* The slot has the cell's new address. */
		break;
	case HEAP_PHASE_MARK:
		heap_mark_value(visitor, slot);
		break;
	case HEAP_PHASE_CHECK:
		visitor->check(visitor, slot, NULL);
		break;
	}
}

/*
 * Visits count slots that follow one another; first may be NULL when there
 * are none.
 */
void
vm_visit_values(
	struct vm_visitor *visitor,
	vm_value *first,
	size_t count)
{
	size_t index;
	int young;
	int is_cell;

	/* Any walk but a copy looks at each slot by itself. */
	if (visitor->phase != HEAP_PHASE_COPY) {
		if (visitor->phase == HEAP_PHASE_MARK && (m3_knob(3) & 2) != 0) {
			size_t from, k, stop;

			for (from = 0; from < count; from = stop) {
				stop = from + 16U < count ? from + 16U : count;
				for (k = from; k < stop; k++)
					if (vm_value_is_cell(first[k]))
						__builtin_prefetch(vm_value_as_cell(first[k]));
				for (k = from; k < stop; k++)
					vm_visit_value(visitor, &first[k]);
			}
			return;
		}
		for (index = 0; index < count; index++)
			vm_visit_value(visitor, &first[index]);

		/* All of them are visited. */
		return;
	}

	/* A copy passes over most slots by one comparison: a value among the young cells' addresses is one, unless it is made later. */
	for (index = 0; index < count; index++) {
		young = vm_value_is_young(visitor->heap, first[index]);
		if (!young)
			continue;

		/* A value that is made later is no cell. */
		is_cell = vm_value_is_cell(first[index]);
		if (is_cell)
			heap_copy_value(visitor, &first[index]);
	}
}

/*
 * Visits a fixed cell by its address; NULL is passed over.
 *
 * A copy has nothing to do with one, for it neither moves nor frees it, and
 * finds what it refers to by the remember set.  It does not even read the cell:
 * to fetch it would take longer than all else that is done for the slot.  A
 * body that is freed whether this refers to it or not is an error of who does,
 * and the next marking, which comes to the same slots, tells of it.  Its
 * address alone tells of a cell that the copy may move, which has to be visited
 * in its slot.
 */
void
vm_visit_fixed(
	struct vm_visitor *visitor,
	void *cell)
{
	int young;
	int kept;

	/* The structure refers to none. */
	if (cell == NULL)
		return;

	/* What the walk does with it. */
	switch (visitor->phase) {
	case HEAP_PHASE_COPY:
		/* What refers to it would have the old address. */
		young = vm_cell_is_young(visitor->heap, cell);
		assert(!young);
		(void)young;
		break;
	case HEAP_PHASE_MARK:
		/* A copy would free the body with its object all the same. */
		kept = root_is_kept(visitor, cell);
		assert(kept);
		(void)kept;

		/* It is reached. */
		heap_mark_fixed(visitor, cell);
		break;
	case HEAP_PHASE_CHECK:
		visitor->check(visitor, NULL, cell);
		break;
	}
}

/*
 * Records that a cell that is not young may refer to a young one from slot,
 * or from anywhere when slot is NULL.
 */
void
vm_heap_remember(
	struct vm_heap *heap,
	struct vm_cell *owner,
	const vm_value *slot)
{
	int marks;

	/* Of a large cell the next copy visits the marked parts alone. */
	marks = heap_has_marks(owner);
	if (marks)
		root_mark_part(owner, slot);

	/* The cell is listed once, however many slots are told of. */
	heap_remember_cell(heap_space_of(heap), owner);
}

/*
 * Puts a cell that is not young in the remember set, unless it is there.  The
 * marks of a large cell are the caller's.
 *
 * It cannot fail: a cell that finds no place in the list has the bit all the
 * same, and remember_all has the next copy find it by walking the heap.
 */
void
heap_remember_cell(
	struct heap_space *space,
	struct vm_cell *cell)
{
	int error;
	int young;

	/* A copy visits a young cell when it is reached, and moves it, which a list does not follow. */
	young = vm_cell_is_young((struct vm_heap *)(void *)space, cell);
	assert(!young);
	(void)young;

	/* The list has it, or the whole heap is walked. */
	if ((cell->gc & VM_GC_REMEMBERED) != 0U)
		return;

	/* The bit keeps the barrier from coming here for each store. */
	cell->gc |= VM_GC_REMEMBERED;

	/* A copy that walks the heap needs no list. */
	if (space->remember_all)
		return;

	/* Without memory every cell with the bit has to be looked for. */
	error = heap_list_push(space, &space->remembered, cell);
	if (error != 0)
		space->remember_all = 1;
}

/*
 * Makes an object a stale one, which made has replaced: made has all that
 * scripts see of it, and the body, if there is one, is tied to made already.
 *
 * It does not collect, and cannot fail.
 */
void
heap_make_stale(
	struct heap_space *space,
	struct vm_cell *old,
	struct vm_cell *made)
{
	struct vm_object_head *object;
	struct vm_heap *heap;
	int young;

	assert(old != made);
	assert(((old->gc | made->gc) & VM_GC_STALE) == 0U);
	assert((old->type->flags & VM_CELL_OBJECT) != 0U);
	assert((made->type->flags & VM_CELL_OBJECT) != 0U);

	/* The older object says which one is in use, and has no body of its own any more. */
	object = (struct vm_object_head *)(void *)old;
	object->link.newer = vm_value_cell(made);
	old->gc &= ~VM_GC_NATIVE;
	old->gc |= VM_GC_STALE;

	/* A young object that is reached is visited by the next copy, which finds made. */
	heap = (struct vm_heap *)(void *)space;
	young = vm_cell_is_young(heap, old);
	if (young)
		return;

	/* The next copy moves a young made, and has to correct the link; the marks of a large object mean nothing in a stale one. */
	young = vm_cell_is_young(heap, made);
	if (young)
		heap_remember_cell(space, old);
}

/*
 * Adds an address at the end of a list.
 *
 * Returns 0, or ENOMEM: the list is as it was.
 */
int
heap_list_push(
	struct heap_space *space,
	struct heap_list *list,
	void *item)
{
	int error;

	/* A full list grows. */
	error = heap_list_room(space, list, 1U);
	if (error != 0)
		return error;

	/* Succeeded: the item is the last one. */
	list->items[list->count] = item;
	list->count++;
	return 0;
}

/*
 * Makes room for more items than a list has: more of them.
 *
 * Returns 0, or ENOMEM: the list is as it was.
 */
int
heap_list_room(
	struct heap_space *space,
	struct heap_list *list,
	size_t more)
{
	void **items;
	size_t capacity;
	int fail;

	/* There is room. */
	if (more <= list->capacity - list->count)
		return 0;

	/* A list that is too small takes twice the memory, until that is enough. */
	capacity = ROOT_LIST_FIRST;
	if (list->capacity != 0U)
		capacity = list->capacity;

	/* Refuses a size that would wrap. */
	while (capacity - list->count < more) {
		if (capacity > SIZE_MAX / sizeof(*items) / 2U)
			return ENOMEM;

		/* The next size. */
		capacity *= 2U;
	}

	/* A request a test has fail does not reach the library. */
	fail = heap_fail_now(space);
	if (fail)
		return ENOMEM;

	/* The library moves the items when it has to. */
	items = realloc(list->items, capacity * sizeof(*items));
	if (items == NULL)
		return ENOMEM;

	/* Succeeded: the old memory is gone. */
	list->items = items;
	list->capacity = capacity;
	return 0;
}

/*
 * Makes room for more items in a list like heap_list_room, for a caller that
 * could not go on without: what the heap has and does not use is given up for
 * it, like for any memory (vm/heap-fixed.c).
 *
 * Returns 0, or ENOMEM: the list is as it was.
 */
int
heap_list_need(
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
 * Frees the memory of a list, which is empty afterwards and may be used again.
 */
void
heap_list_release(
	struct heap_list *list)
{
	/* The items are addresses alone. */
	free(list->items);
	list->items = NULL;
	list->count = 0;
	list->capacity = 0;
}

/*
 * Pins an array that may grow and move: each collection visits the count
 * values from *first on, as the two variables say then.
 *
 * pin is a local variable of the caller, filled here; it and the two
 * variables stay where they are while the pin is on.  The values below
 * *count are written before *count says so.
 */
void
vm_pin_vector(
	struct vm_heap *heap,
	struct vm_pin_vector *pin,
	vm_value *const *first,
	const size_t *count)
{
	/* Where the array's address and its count are, read by each collection. */
	pin->first = first;
	pin->count = count;
	vm_pin_push(heap, pin, ROOT_PINS_VECTOR);
}

/*
 * Pins the values of a vector, whose items are vm_values: each collection
 * visits as many as it holds then.
 *
 * The vector's structure stays where it is while the pin is on; it may
 * grow, shrink and be released (it is empty afterwards).
 */
void
vm_pin_wb_vector(
	struct vm_heap *heap,
	const struct wb_vector *vector)
{
	/* The items are read as values. */
	assert(vector->item_size == sizeof(vm_value));

	/* Where the items' address and their count are, read by each collection. */
	vm_pin_push(heap, (void *)(uintptr_t)vector, ROOT_PINS_WB_VECTOR);
}

/*
 * Takes off the pin of one variable before its function ends, for a slot
 * that goes away earlier.  The pins made after it stay.
 *
 * mark is the height the function took as it began (vm_pin_enter), and the
 * pin is one it made since: without a caller's pin the function's
 * vm_pin_leave would leave one of its own on, whose variable is gone.
 */
void
vm_unpin_local(
	struct vm_heap *heap,
	size_t mark,
	const vm_value *slot)
{
	struct vm_heap_head *head;
	size_t index;

	/* Finds the variable's last pin among the function's own, near the top as a rule. */
	head = &heap_space_of(heap)->head;
	index = head->pin_count;
	while (index > mark && head->pins[index - 1U].address != (const void *)slot)
		index--;

	/* One that is not there is a caller's, or was taken off already. */
	assert(index > mark);

	/* Closes the gap, with the entries above it in their order. */
	memmove(&head->pins[index - 1U], &head->pins[index], (head->pin_count - index) * sizeof(struct vm_pin_entry));
	head->pin_count--;
}

/*
 * Commits as many entries of the table of pins again as are committed, for
 * vm_pin_push; without them the program ends.
 *
 * It is no request that a test has fail (heap_fail_now): there is no caller
 * that could go on.
 */
void
vm_pin_grow(
	struct vm_heap *heap)
{
	struct vm_heap_head *head;
	size_t offset;
	int error;

	/* The table was made for more pins than any stack of functions has. */
	head = &heap_space_of(heap)->head;
	if (head->pin_committed >= ROOT_PINS_MAX) {
		fprintf(stderr, "browser: too many values pinned by the running functions\n");
		abort();
	}

	/* The entries after those committed. */
	offset = head->pin_committed * sizeof(struct vm_pin_entry);
	error = wb_os_commit(head->pins, offset, offset);
	if (error != 0) {
		fprintf(stderr, "browser: out of memory for the values pinned by the running functions\n");
		abort();
	}

	/* The stack may grow to twice its height. */
	head->pin_committed *= 2U;
}

/*
 * Commits as many entries of the table of pins again when more than half of
 * them are in use, where that may still fail: then the table stays as it is.
 *
 * Returns 0, or ENOMEM when more than half are in use and the table does not
 * grow.  It never collects.
 */
int
vm_pin_ready(
	struct vm_heap *heap)
{
	struct heap_space *space;
	struct vm_heap_head *head;
	size_t offset;
	int fail;
	int error;

	/* Half of it does for the functions that are entered until this is asked again, as a rule. */
	space = heap_space_of(heap);
	head = &space->head;
	if (head->pin_count <= head->pin_committed / 2U)
		return 0;

	/* The whole table is there. */
	if (head->pin_committed >= ROOT_PINS_MAX)
		return ENOMEM;

	/* A request a test has fail does not reach the system. */
	fail = heap_fail_now(space);
	if (fail)
		return ENOMEM;

	/* The entries after those committed. */
	offset = head->pin_committed * sizeof(struct vm_pin_entry);
	error = wb_os_commit(head->pins, offset, offset);
	if (error != 0)
		return ENOMEM;

	/* Succeeded: the stack may grow to twice its height. */
	head->pin_committed *= 2U;
	return 0;
}

/*
 * Pins a slot that outlives the running function, which holds a value
 * already, until vm_unpin_global.
 *
 * Returns 0, or ENOMEM (the slot is not pinned).
 */
int
vm_pin_global(
	struct vm_heap *heap,
	vm_value *slot)
{
	struct heap_space *space;
	int error;

	/* Adds the slot to the list. */
	space = heap_space_of(heap);
	error = heap_list_push(space, &space->globals, slot);
	if (error != 0)
		return error;

	/* Succeeded: every collection visits the slot. */
	return 0;
}

/*
 * Takes off the pin of a long-lived slot, which is pinned.
 */
void
vm_unpin_global(
	struct vm_heap *heap,
	const vm_value *slot)
{
	struct heap_list *globals;
	size_t index;

	/* Finds the slot, the ones pinned last first. */
	globals = &heap_space_of(heap)->globals;
	index = globals->count;
	while (index > 0U && globals->items[index - 1U] != (const void *)slot)
		index--;

	/* One that is not there was taken off twice, or is not the one meant. */
	assert(index > 0U);

	/* Moves the last one into its place. */
	globals->items[index - 1U] = globals->items[globals->count - 1U];
	globals->count--;
}

/*
 * Registers a function that visits a structure's slots at every collection,
 * until vm_root_remove with the same function and context.  A pair is
 * registered once.
 *
 * flags: 0, or VM_ROOT_FIXED_ONLY: then a copy does not call it.
 * Returns 0, or ENOMEM (the function is not registered).
 */
int
vm_root_add(
	struct vm_heap *heap,
	vm_root_visit visit,
	void *context,
	unsigned flags)
{
	struct heap_space *space;
	const struct heap_root *roots;
	struct heap_root root;
	size_t index;
	int fail;
	int error;

	/* A pair registered twice would stay after its one removal, with a context that is gone. */
	space = heap_space_of(heap);
	roots = space->roots.items;
	(void)roots;
	for (index = 0; index < space->roots.count; index++)
		assert(roots[index].visit != visit || roots[index].context != context);

	/* A request a test has fail does not reach the library. */
	fail = heap_fail_now(space);
	if (fail)
		return ENOMEM;

	/* Adds the function to the list. */
	root.visit = visit;
	root.context = context;
	root.flags = flags;
	error = wb_vector_push(&space->roots, &root);
	if (error != 0)
		return error;

	/* Succeeded: the collections call the function. */
	return 0;
}

/*
 * Removes a function registered with the same context.
 */
void
vm_root_remove(
	struct vm_heap *heap,
	vm_root_visit visit,
	void *context)
{
	struct heap_space *space;
	struct heap_root *roots;
	size_t index;

	/* Finds the pair, the ones registered last first. */
	space = heap_space_of(heap);
	roots = space->roots.items;
	index = space->roots.count;
	while (index > 0U && (roots[index - 1U].visit != visit || roots[index - 1U].context != context))
		index--;

	/* One that is not there was taken off twice, or is not the one meant. */
	assert(index > 0U);

	/* Moves the last one into its place. */
	roots[index - 1U] = roots[space->roots.count - 1U];
	wb_vector_pop(&space->roots);
}

/*
 * Begins a stretch of code in which nothing may collect; the stretches nest.
 * An allocation in one takes its place among the tenured cells when the
 * nursery is full.
 */
void
vm_no_gc_begin(
	struct vm_heap *heap)
{
	/* How many stretches the running code is in. */
	heap_space_of(heap)->no_gc++;
}

/*
 * Ends the stretch vm_no_gc_begin began last.
 */
void
vm_no_gc_end(
	struct vm_heap *heap)
{
	struct heap_space *space;

	/* An end without its beginning would end a caller's stretch. */
	space = heap_space_of(heap);
	assert(space->no_gc > 0U);

	/* At 0 the running code is in none. */
	space->no_gc--;
}

/* Visits the slots every entry of the stack of pins stands for. */
static void
root_visit_pins(
	struct vm_visitor *visitor)
{
	const struct vm_heap_head *head;
	const struct vm_pin_vector *vector;
	const struct wb_vector *values;
	size_t index;

	/* A growing array is where its owner says it is now. */
	head = &heap_space_of(visitor->heap)->head;
	for (index = 0; index < head->pin_count; index++) {
		if (head->pins[index].count == ROOT_PINS_VECTOR) {
			vector = head->pins[index].address;
			vm_visit_values(visitor, *vector->first, *vector->count);
		} else if (head->pins[index].count == ROOT_PINS_WB_VECTOR) {
			values = head->pins[index].address;
			vm_visit_values(visitor, values->items, values->count);
		} else {
			vm_visit_values(visitor, head->pins[index].address, head->pins[index].count);
		}
	}
}

/* Visits the bodies that every copy visits, reached or not. */
static void
root_visit_always(
	struct vm_visitor *visitor)
{
	const struct heap_list *always;
	size_t index;

	/* The object of each, and the slots of its class. */
	always = &heap_space_of(visitor->heap)->always;
	for (index = 0; index < always->count; index++)
		heap_native_visit(visitor, always->items[index]);
}

/* Marks the part of a large cell that slot begins in, or every part when the slot is not in the cell or NULL. */
static void
root_mark_part(
	struct vm_cell *cell,
	const vm_value *slot)
{
	struct heap_large *large;
	uintptr_t offset;

	/* How far into the cell the slot is; one before the cell comes out larger than any cell. */
	large = heap_large_of(cell);
	offset = (uintptr_t)slot - (uintptr_t)cell;

	/* A slot in memory the cell owns belongs to no part of it. */
	if (slot == NULL || offset >= (uintptr_t)cell->size * 8U) {
		memset(large->marks, 1, large->mark_count);
		return;
	}

	/* The part the slot begins in, which visit_range finds it by. */
	large->marks[offset / HEAP_CARD] = 1U;
}

/* Tells whether a fixed cell lives as long as the visitor's owner refers to it: an owned body does so with its object alone. */
static int
root_is_kept(
	const struct vm_visitor *visitor,
	const struct vm_cell *cell)
{
	const struct vm_native *native;
	vm_value owner;
	int owned;

	/* An owned body that a copy has freed already is one that somebody else referred to. */
	assert(cell->type != NULL);

	/* Any other cell is freed when nothing refers to it. */
	owned = vm_cell_is_owned(cell);
	if (!owned)
		return 1;

	/* Nobody's slots are visited: it is a root. */
	if (visitor->owner == NULL)
		return 0;

	/* The object names its own body. */
	owner = vm_value_cell(visitor->owner);
	native = (const struct vm_native *)(const void *)cell;
	if (native->object == owner)
		return 1;

	/* Somebody else does. */
	return 0;
}

#endif
