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
 * record that says where the array and its count are (struct vm_pin_vector)
 * or of the vector itself (struct wb_vector).
 *
 * A pin cannot fail: a caller has no way out that would not hold the value
 * unknown to the collector.  So the last PINS_SPARE entries committed are kept
 * back: head.pin_committed says where they begin.  When the stack comes there
 * and the table cannot grow, they are given to the running functions, and from
 * then on every check of the C stack (vm_stack_check), which each call of a
 * native or of a script from C makes, throws a RangeError, until the stack is
 * below them again.  The program ends only when they are used up too, which
 * takes more pins between two checks than any function nests.
 */

#if !VM_HEAP_NEW

#include "vm/internal.h"
#include "base/os-system.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most entries of the table, and how many are committed with the heap. */
#define PINS_MAX	((size_t)1024U * 1024U)
#define PINS_FIRST	((size_t)256U)

/* The entries kept back for the functions that run when the table cannot grow: more than are pinned between two checks of the C stack. */
#define PINS_SPARE	((size_t)8192U)

/* The bytes after the last entry that are never committed: a page of any system. */
#define PINS_GUARD	((size_t)64U * 1024U)

/* The address space of a heap's table. */
#define PINS_BYTES	(PINS_MAX * sizeof(struct vm_pin_entry) + PINS_GUARD)

/* The counts of the entries whose address is that of a struct vm_pin_vector, and of a struct wb_vector of values. */
#define PINS_VECTOR	((size_t)-1)
#define PINS_WB_VECTOR	((size_t)-2)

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

/*
 * How often the end of a round dropped pins that were left
 * (vm_pin_round_end), in the whole process: only the first time is reported.
 * It is changed with atomic operations, for heaps may have their own threads.
 */
static unsigned pins_left_told;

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

	/* The first entries, and those kept back after them, can be written from the start. */
	heap->head.pins = memory;
	error = wb_os_commit(memory, 0, (PINS_FIRST + PINS_SPARE) * sizeof(struct vm_pin_entry));
	if (error != 0)
		return ENOMEM;
	heap->head.pin_committed = PINS_FIRST;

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
	wb_os_release(heap->head.pins, PINS_BYTES);
	heap->head.pins = NULL;
	heap->head.pin_count = 0;
	heap->head.pin_committed = 0;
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
	const struct wb_vector *values;
	struct vm_visitor visitor;
	struct pin_root *roots;
	vm_value **slots;
	size_t index;

	/* What the slots and the root functions are visited with. */
	visitor.heap = heap;

	/* The highest the stack of pins was at any collection. */
	if (heap->head.pin_count > heap->pin_peak)
		heap->pin_peak = heap->head.pin_count;

	/* The pins of the running functions; a growing array is where its owner says it is now. */
	for (index = 0; index < heap->head.pin_count; index++) {
		if (heap->head.pins[index].count == PINS_VECTOR) {
			vector = heap->head.pins[index].address;
			vm_visit_values(&visitor, *vector->first, *vector->count);
		} else if (heap->head.pins[index].count == PINS_WB_VECTOR) {
			values = heap->head.pins[index].address;
			vm_visit_values(&visitor, values->items, values->count);
		} else {
			vm_visit_values(&visitor, heap->head.pins[index].address, heap->head.pins[index].count);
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
	vm_pin_push(heap, pin, PINS_VECTOR);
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
	vm_pin_push(heap, (void *)(uintptr_t)vector, PINS_WB_VECTOR);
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
	index = heap->head.pin_count;
	while (index > mark && heap->head.pins[index - 1U].address != (const void *)slot)
		index--;
	assert(index > mark);

	/* Closes the gap, with the entries above it in their order. */
	memmove(&heap->head.pins[index - 1U], &heap->head.pins[index], (heap->head.pin_count - index) * sizeof(struct vm_pin_entry));
	heap->head.pin_count--;
}

/*
 * Ends a round of the program's loop, where no C code that pins a slot or
 * holds the address of an object's memory is running: frees the memory that
 * waits for it (vm_heap_free_later), and takes off the pins that functions
 * which returned left on the stack.
 *
 * A pin left behind names a variable that is gone, which every collection
 * would read.  While a script or a native function runs, the pins are of
 * functions that run too, and nothing is taken off or freed.  In the test
 * of moving (VM_GC_MOVE=1) a pin that is left ends the program; otherwise it
 * is dropped, which the process reports the first time, and the next round
 * begins without it.  The collections of the round it was left in have read
 * it.
 */
void
vm_pin_round_end(
	struct vm_heap *heap)
{
	unsigned told;

	/* The functions that pinned the slots or hold the addresses are still running, here or on the thread the heap is lent to. */
	if (heap->script_depth != 0U || heap->native_depth != 0U || heap->lent != 0U)
		return;

	/* A job that ended without a checkpoint keeps nothing any more either. */
	vm_kept_clear(heap);

	/* No function holds the address of the memory that waits. */
	heap_later_free(heap);

	/* No function left a pin. */
	if (heap->head.pin_count == 0U)
		return;

	/* The test ends at the first pin left. */
	if (heap->move_stress) {
		fprintf(stderr, "browser: gc: %lu slots are pinned by functions that returned\n", (unsigned long)heap->head.pin_count);
		abort();
	}

	/* Says so once: the function would leave its pins in every round. */
	told = portable_atomic_fetch_add(&pins_left_told, 1U, PORTABLE_RELAXED);
	if (told == 0U)
		fprintf(stderr, "browser: gc: dropped %lu slots pinned by functions that returned\n", (unsigned long)heap->head.pin_count);

	/* No running function has a pin. */
	heap->head.pin_count = 0;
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
 * nest.  It is counted only: a collection in one is not stopped, but ends a
 * program of the test of moving (VM_GC_TEST_STACK).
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

/*
 * Makes room for another pin, for vm_pin_push: commits as many entries of the
 * table again as are in use, or gives the entries kept back when the system
 * commits no more or the table is whole.  Without those either the program ends.
 */
void
vm_pin_grow(
	struct vm_heap *heap)
{
	size_t committed;
	size_t more;
	int error;

	/* The functions entered since the last check of the C stack used up what was kept back. */
	if (heap->pins_short) {
		fprintf(stderr, "browser: out of memory for the values pinned by the running functions (%lu pins)\n", (unsigned long)heap->head.pin_count);
		abort();
	}

	/* As many again as are in use, as far as the table goes. */
	committed = heap->head.pin_committed + PINS_SPARE;
	more = heap->head.pin_committed;
	if (more > PINS_MAX - committed)
		more = PINS_MAX - committed;

	/* The entries after those committed; as many as before stay kept back. */
	error = ENOMEM;
	if (more != 0U)
		error = wb_os_commit(heap->head.pins, committed * sizeof(struct vm_pin_entry), more * sizeof(struct vm_pin_entry));
	if (error == 0) {
		heap->head.pin_committed += more;
		return;
	}

	/* The running functions get the ones kept back, and the next check of the C stack goes the long way, which throws. */
	heap->head.pin_committed = committed;
	heap->pins_short = 1;
	heap->stack_budget = 0;
}

/*
 * Tells whether the running functions use the entries of the table of pins that
 * are kept back, for the check of the C stack; when they are done with them,
 * they are kept back again.
 */
int
heap_pins_short(
	struct vm_heap *heap)
{
	/* The table grew whenever it had to. */
	if (!heap->pins_short)
		return 0;

	/* A pin still is in one of them. */
	if (heap->head.pin_count > heap->head.pin_committed - PINS_SPARE)
		return 1;

	/* None is: the next function that needs them asks the system again first. */
	heap->head.pin_committed -= PINS_SPARE;
	heap->pins_short = 0;
	return 0;
}

#endif
