/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What C code tells the collector about the values it holds, and how it
 * writes and compares them.
 *
 * A value C code keeps over anything that may collect is in a slot the
 * collector knows, which it reads and writes at every collection:
 *
 * - a local variable or a parameter is pinned (vm_pin_local and the other
 *   vm_pin_ functions).  The pins are a stack: a function takes the height
 *   as it begins (vm_pin_enter) and gives it back on every way out
 *   (vm_pin_leave).  A native function the engine calls (vm_call, a script)
 *   may leave them to it, which puts the height back when the native
 *   returns, whatever it returns; C code that calls one by its pointer does
 *   not, so a native that is called so leaves none.
 * - a variable of the file's, or a slot of a structure that lives long, is
 *   a global pin (vm_pin_global) until it is taken off again.
 * - a structure with many slots gives a function that visits each of them
 *   (vm_root_add).
 *
 * A pinned slot holds a value whenever the collector may look, never bytes
 * nobody wrote.  Its cell may be moved: a pointer taken out of the slot
 * (vm_object_of) is good until the next call that may collect, and is taken
 * out anew after it.  A cell is therefore never known by its address: two
 * values are the same object when vm_same_object says so.
 *
 * vm/vm.h includes this file at its end; the bodies are in vm/heap-pin.c.
 */

#ifndef KEILAND_BROWSER_VM_GC_H
#define KEILAND_BROWSER_VM_GC_H

#include "vm/vm.h"

#include <stddef.h>

/* A property's key: a string or a symbol. */
typedef vm_value vm_key;

/*
 * A walk of the collector over slots: a function that visits a structure's
 * slots (vm_root_visit) is given one and hands it on.  heap is the heap
 * whose collection runs.
 */
struct vm_visitor {
	struct vm_heap *heap;
};

/* Visits every slot of a structure (vm_visit_value and the others); it neither allocates in the heap nor writes. */
typedef void (*vm_root_visit)(struct vm_visitor *visitor, void *context);

/* vm_root_add: the visitor has only cells that are never moved (vm_visit_fixed). */
#define VM_ROOT_FIXED_ONLY	0x1U

/*
 * A pinned array that grows: where its owner keeps the array's address and
 * its count, read anew by each collection.  It is a local variable beside
 * the array's own, and vm_pin_vector fills it.
 */
struct vm_pin_vector {
	vm_value *const *first;
	const size_t *count;
};

/* The two constants in slots, for a parameter that takes a slot's address. */
extern const vm_value vm_undefined_slot;
extern const vm_value vm_null_slot;

/* The pins of the running C functions, a stack. */
size_t vm_pin_enter(const struct vm_heap *heap);
void vm_pin_leave(struct vm_heap *heap, size_t mark);
void vm_pin_local(struct vm_heap *heap, vm_value *slot);
void vm_pin_local_values(struct vm_heap *heap, vm_value *first, size_t count);
void vm_pin_vector(struct vm_heap *heap, struct vm_pin_vector *pin, vm_value *const *first, const size_t *count);
void vm_unpin_local(struct vm_heap *heap, size_t mark, const vm_value *slot);

/* Pins a parameter that was passed by value, which holds its value already; parameter is its address. */
#define vm_pin_argument(heap, parameter)	vm_pin_local_values((heap), (parameter), 1U)

/* The slots that outlive a call. */
int vm_pin_global(struct vm_heap *heap, vm_value *slot);
void vm_unpin_global(struct vm_heap *heap, const vm_value *slot);
int vm_root_add(struct vm_heap *heap, vm_root_visit visit, void *context, unsigned flags);
void vm_root_remove(struct vm_heap *heap, vm_root_visit visit, void *context);

/* A stretch of code that must not collect, for it holds a pointer no slot has.  The two only count the stretches: nothing stops a collection in one. */
void vm_no_gc_begin(struct vm_heap *heap);
void vm_no_gc_end(struct vm_heap *heap);

/* The three values of a descriptor are one run of slots (vm_pin_descriptor). */
_Static_assert(offsetof(struct vm_descriptor, getter) == offsetof(struct vm_descriptor, value) + sizeof(vm_value) &&
	       offsetof(struct vm_descriptor, setter) == offsetof(struct vm_descriptor, getter) + sizeof(vm_value),
	       "the values of a descriptor follow one another");

/* Pins the three values of a descriptor, a local variable, as vm_pin_local_values does: they have been given values already. */
static __inline void
vm_pin_descriptor(
	struct vm_heap *heap,
	struct vm_descriptor *descriptor)
{
	/* The value, the getter and the setter, as one entry of the stack. */
	vm_pin_local_values(heap, &descriptor->value, 3U);
}

/* Visits a slot: its cell, if it holds one, is kept, and the slot has the cell's address after the collection. */
static __inline void
vm_visit_value(
	struct vm_visitor *visitor,
	vm_value *slot)
{
	/* The heap's own visit skips the numbers, the constants and the empty value. */
	vm_heap_visit_value(visitor->heap, slot);
}

/* Visits count slots that follow one another. */
static __inline void
vm_visit_values(
	struct vm_visitor *visitor,
	vm_value *first,
	size_t count)
{
	size_t index;

	/* Each slot by itself. */
	for (index = 0; index < count; index++)
		vm_heap_visit_value(visitor->heap, &first[index]);
}

/* Visits a cell that is never moved, by its address; NULL is nothing. */
static __inline void
vm_visit_fixed(
	struct vm_visitor *visitor,
	void *cell)
{
	/* Marking by value leaves the cell where it is. */
	vm_heap_mark(visitor->heap, cell);
}

/*
 * Stores a value in a slot of a cell, owner, and tells the collector of it.
 * The slot is in the cell or in an array the cell owns.
 */
static PORTABLE_ALWAYS_INLINE void
vm_write(
	struct vm_heap *heap,
	void *owner,
	vm_value *slot,
	vm_value value)
{
	/* The store, then the barrier, which looks at what was stored. */
	*slot = value;
	vm_heap_barrier_value(heap, owner, value);
}

/* Tells the collector that count slots of a cell, owner, from first on were just written (copied or moved). */
static PORTABLE_ALWAYS_INLINE void
vm_write_range(
	struct vm_heap *heap,
	void *owner,
	const vm_value *first,
	size_t count)
{
	/* The owner is remembered whole, so where the slots are does not matter. */
	(void)first;
	(void)count;
	vm_heap_barrier_owner(heap, owner);
}

/* Reports the object of an object's value, good until the next call that may collect. */
static PORTABLE_ALWAYS_INLINE struct vm_object *
vm_object_of(
	vm_value value)
{
	/* An object begins with its cell. */
	return (struct vm_object *)(void *)vm_value_as_cell(value);
}

/* Reports the object of a slot that holds one, and leaves in the slot the address it reports. */
static PORTABLE_ALWAYS_INLINE struct vm_object *
vm_object_fix(
	vm_value *slot)
{
	/* The slot has the object's address. */
	return vm_object_of(*slot);
}

/* Tells whether two objects' values are the same object. */
static PORTABLE_ALWAYS_INLINE int
vm_same_object(
	vm_value left,
	vm_value right)
{
	/* An object has one address. */
	return left == right;
}

#endif
