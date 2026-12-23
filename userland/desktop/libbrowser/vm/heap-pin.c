/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The slots C code tells the collector of (vm/gc.h): the pins of the
 * running functions, the slots that live long, and the functions that visit
 * a structure's slots.
 *
 * The pins of the running functions are one table, a stack that grows and
 * shrinks as functions are entered and left.  Its address space is reserved
 * with the heap, so that it never moves, and its memory is committed as the
 * stack first gets that high.  An entry is the address of the first of
 * count slots, or, for an array that may grow and move, the address of the
 * record that says where the array and its count are (struct vm_pin_vector).
 *
 * A pin cannot fail: a caller has no way out that would not hold the value
 * unknown to the collector.  A table that cannot grow ends the program,
 * which only a recursion no check of the C stack stopped comes to.
 */

#include "vm/internal.h"
#include "base/os-system.h"

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most entries of the table, and how many are committed with the heap. */
#define PINS_MAX	((size_t)1024U * 1024U)
#define PINS_FIRST	((size_t)256U)

/* The bytes after the last entry that are never committed: a page of any system. */
#define PINS_GUARD	((size_t)64U * 1024U)

/* The address space of a heap's table. */
#define PINS_BYTES	(PINS_MAX * sizeof(struct vm_pin_entry) + PINS_GUARD)

/* The count of an entry whose address is that of a struct vm_pin_vector. */
#define PINS_VECTOR	((size_t)-1)

/* One function that visits the slots of a structure (vm_root_add), called with its context at every collection. */
struct pin_root {
	vm_root_visit visit;
	void *context;
	unsigned flags;
};

/* The undefined value in a slot that is never written, as an argument for a parameter that takes a slot. */
const vm_value vm_undefined_slot = VM_VALUE_UNDEFINED;

/* The null value in a slot that is never written, for the same use. */
const vm_value vm_null_slot = VM_VALUE_NULL;

static void pin_push(struct vm_heap *heap, void *address, size_t count);
static void pin_grow(struct vm_heap *heap);

/*
 * Makes the tables of a new heap's pins.
 *
 * Returns 0, or ENOMEM (heap_pins_destroy may be called all the same).
 */
int
heap_pins_create(
	struct vm_heap *heap)
{
	void *memory;
	int error;

	/* The lists of the long-lived slots, which take their memory when first used. */
	wb_vector_init(&heap->pin_globals, sizeof(vm_value *));
	wb_vector_init(&heap->pin_roots, sizeof(struct pin_root));

	/* Reserves the whole table, so that an entry never moves. */
	memory = NULL;
	error = wb_os_reserve(PINS_BYTES, &memory);
	if (error != 0)
		return ENOMEM;

	/* The first entries can be written from the start. */
	heap->pins = memory;
	error = wb_os_commit(memory, 0, PINS_FIRST * sizeof(struct vm_pin_entry));
	if (error != 0)
		return ENOMEM;
	heap->pin_committed = PINS_FIRST;

	/* Succeeded: the table is empty and ready. */
	return 0;
}

/*
 * Frees the tables of a heap's pins, of one whose creation failed too.
 */
void
heap_pins_destroy(
	struct vm_heap *heap)
{
	/* The lists, and the table's address space with what was committed of it. */
	wb_vector_release(&heap->pin_globals);
	wb_vector_release(&heap->pin_roots);
	wb_os_release(heap->pins, PINS_BYTES);
	heap->pins = NULL;
	heap->pin_count = 0;
	heap->pin_committed = 0;
}

/*
 * Visits every slot C code told the heap of: the pins of the running
 * functions, the long-lived slots, and what each root function visits.
 *
 * A collection calls it as it marks the roots and again as it writes the
 * new addresses of the cells it moved.
 */
void
heap_pins_visit(
	struct vm_heap *heap)
{
	const struct vm_pin_vector *vector;
	struct vm_visitor visitor;
	struct pin_root *roots;
	vm_value **slots;
	size_t index;

	/* What the slots and the root functions are visited with. */
	visitor.heap = heap;

	/* The highest the stack of pins was at any collection. */
	if (heap->pin_count > heap->pin_peak)
		heap->pin_peak = heap->pin_count;

	/* The pins of the running functions; a growing array is where its owner says it is now. */
	for (index = 0; index < heap->pin_count; index++) {
		if (heap->pins[index].count == PINS_VECTOR) {
			vector = heap->pins[index].address;
			vm_visit_values(&visitor, *vector->first, *vector->count);
		} else {
			vm_visit_values(&visitor, heap->pins[index].address, heap->pins[index].count);
		}
	}

	/* The slots that live long. */
	slots = heap->pin_globals.items;
	for (index = 0; index < heap->pin_globals.count; index++)
		vm_visit_value(&visitor, slots[index]);

	/* The structures that visit their own slots. */
	roots = heap->pin_roots.items;
	for (index = 0; index < heap->pin_roots.count; index++)
		roots[index].visit(&visitor, roots[index].context);
}

/*
 * Reports the height of the stack of pins, for vm_pin_leave at the end of
 * the function that asks.
 */
size_t
vm_pin_enter(
	const struct vm_heap *heap)
{
	/* The entries in use now, all of them callers'. */
	return heap->pin_count;
}

/*
 * Takes off every pin made since vm_pin_enter reported mark.
 */
void
vm_pin_leave(
	struct vm_heap *heap,
	size_t mark)
{
	/* A stack lower than the mark lost pins of a caller, which holds values nobody visits. */
	assert(mark <= heap->pin_count);

	/* The entries above the mark are free again. */
	heap->pin_count = mark;
}

/*
 * Pins a local variable that has no value yet: it is undefined afterwards.
 */
void
vm_pin_local(
	struct vm_heap *heap,
	vm_value *slot)
{
	/* The slot holds a value before the collector can look at it. */
	*slot = VM_VALUE_UNDEFINED;
	pin_push(heap, slot, 1U);
}

/*
 * Pins count values that follow one another, each of which holds a value
 * already (count may be 0).  They must not move while they are pinned.
 */
void
vm_pin_local_values(
	struct vm_heap *heap,
	vm_value *first,
	size_t count)
{
	/* One entry stands for all of them. */
	pin_push(heap, first, count);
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
	pin_push(heap, pin, PINS_VECTOR);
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
	size_t index;

	/* Finds the variable's last pin among the function's own, near the top as a rule. */
	index = heap->pin_count;
	while (index > mark && heap->pins[index - 1U].address != (const void *)slot)
		index--;
	assert(index > mark);

	/* Closes the gap, with the entries above it in their order. */
	memmove(&heap->pins[index - 1U], &heap->pins[index], (heap->pin_count - index) * sizeof(struct vm_pin_entry));
	heap->pin_count--;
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
	int error;

	/* Adds the slot to the list. */
	error = wb_vector_push(&heap->pin_globals, &slot);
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
	vm_value **slots;
	size_t index;

	/* Finds the slot, the ones pinned last first; one that is not there was taken off twice, or is not the one meant. */
	slots = heap->pin_globals.items;
	index = heap->pin_globals.count;
	while (index > 0U && slots[index - 1U] != slot)
		index--;
	assert(index > 0U);

	/* Moves the last one into its place. */
	slots[index - 1U] = slots[heap->pin_globals.count - 1U];
	wb_vector_pop(&heap->pin_globals);
}

/*
 * Registers a function that visits a structure's slots at every collection,
 * until vm_root_remove with the same function and context.  A pair is
 * registered once.
 *
 * flags: 0, or VM_ROOT_FIXED_ONLY.
 * Returns 0, or ENOMEM (the function is not registered).
 */
int
vm_root_add(
	struct vm_heap *heap,
	vm_root_visit visit,
	void *context,
	unsigned flags)
{
	const struct pin_root *roots;
	struct pin_root root;
	size_t index;
	int error;

	/* A pair registered twice would stay after its one removal, with a context that is gone. */
	roots = heap->pin_roots.items;
	for (index = 0; index < heap->pin_roots.count; index++)
		assert(roots[index].visit != visit || roots[index].context != context);

	/* Adds the function to the list. */
	root.visit = visit;
	root.context = context;
	root.flags = flags;
	error = wb_vector_push(&heap->pin_roots, &root);
	if (error != 0)
		return error;

	/* Succeeded: every collection calls the function. */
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
	struct pin_root *roots;
	size_t index;

	/* Finds the pair, the ones registered last first; one that is not there was removed twice, or is not the one meant. */
	roots = heap->pin_roots.items;
	index = heap->pin_roots.count;
	while (index > 0U && (roots[index - 1U].visit != visit || roots[index - 1U].context != context))
		index--;
	assert(index > 0U);

	/* Moves the last one into its place. */
	roots[index - 1U] = roots[heap->pin_roots.count - 1U];
	wb_vector_pop(&heap->pin_roots);
}

/*
 * Begins a stretch of code in which nothing may collect; the stretches
 * nest.  It is counted only: a collection in one is not stopped.
 */
void
vm_no_gc_begin(
	struct vm_heap *heap)
{
	/* How many stretches the running code is in. */
	heap->no_gc++;
}

/*
 * Ends the stretch vm_no_gc_begin began last.
 */
void
vm_no_gc_end(
	struct vm_heap *heap)
{
	/* An end without its beginning would end a caller's stretch. */
	assert(heap->no_gc > 0U);

	/* At 0 the running code is in none. */
	heap->no_gc--;
}

/* Puts an entry on the stack of pins, growing the table first when it is full. */
static void
pin_push(
	struct vm_heap *heap,
	void *address,
	size_t count)
{
	/* A full table grows, or ends the program. */
	if (heap->pin_count == heap->pin_committed)
		pin_grow(heap);

	/* The entry, which counts from here on. */
	heap->pins[heap->pin_count].address = address;
	heap->pins[heap->pin_count].count = count;
	heap->pin_count++;
}

/* Commits as many entries again as are committed; without them the program ends. */
static void
pin_grow(
	struct vm_heap *heap)
{
	size_t offset;
	int error;

	/* The table was made for more pins than any stack of functions has. */
	if (heap->pin_committed >= PINS_MAX) {
		fprintf(stderr, "browser: too many values pinned by the running functions\n");
		abort();
	}

	/* The entries after those committed. */
	offset = heap->pin_committed * sizeof(struct vm_pin_entry);
	error = wb_os_commit(heap->pins, offset, offset);
	if (error != 0) {
		fprintf(stderr, "browser: out of memory for the values pinned by the running functions\n");
		abort();
	}
	heap->pin_committed *= 2U;
}
