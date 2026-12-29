/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The older ways to visit a slot, and to tell the collector of a store, for a
 * program built with the heap of vm/cell.h (VM_HEAP_NEW): the names are those
 * of the older heap, whose functions are given the heap and not the visitor.
 * They are here only as long as a file of the engine still calls them;
 * vm/heap-bridge.c has the functions that are not inline.
 *
 * With this heap a reference that is visited by value cannot keep a cell where
 * it is.  One that turns out to be to a cell that a copy moves ends the program
 * there, for the owner of the reference would be left with the old address.
 *
 * vm/vm.h includes this file; nothing else does.
 */

#ifndef KEILAND_BROWSER_VM_HEAP_BRIDGE_H
#define KEILAND_BROWSER_VM_HEAP_BRIDGE_H

#include "vm/heap-space.h"

/* Visits a cell by value: NULL, a fixed one, or one that no copy moves now. */
void vm_heap_mark(struct vm_heap *heap, struct vm_cell *cell);
void vm_heap_mark_value(struct vm_heap *heap, vm_value value);

/* Visits a slot that has the address of a cell or NULL, and one that has a value. */
void vm_heap_visit(struct vm_heap *heap, struct vm_cell **slot);
void vm_heap_visit_value(struct vm_heap *heap, vm_value *slot);

/* Tells the collector that an owner that is not young may have come to refer to any young cell. */
static PORTABLE_ALWAYS_INLINE void
vm_heap_barrier_owner(
	struct vm_heap *heap,
	struct vm_cell *owner)
{
	int young;

	/* A young owner is visited whole. */
	young = vm_cell_is_young(heap, owner);
	if (young)
		return;

	/* One in the remember set needs no more, but the marks of a large one say which parts to visit. */
	if ((owner->gc & (VM_GC_REMEMBERED | VM_GC_LARGE)) == VM_GC_REMEMBERED)
		return;

	/* The owner joins the set, with all its parts. */
	vm_heap_remember(heap, owner, NULL);
}

/* Tells the collector of a value that was stored somewhere in an owner. */
static PORTABLE_ALWAYS_INLINE void
vm_heap_barrier_value(
	struct vm_heap *heap,
	struct vm_cell *owner,
	vm_value value)
{
	int young;

	/* Only a young cell has to be found. */
	young = vm_value_is_young(heap, value);
	if (young)
		vm_heap_barrier_owner(heap, owner);
}

/* Tells the collector of the address of a cell, or NULL, that was stored somewhere in an owner. */
static PORTABLE_ALWAYS_INLINE void
vm_heap_barrier(
	struct vm_heap *heap,
	struct vm_cell *owner,
	const void *cell)
{
	/* Its address is its value, and NULL is no young cell's. */
	vm_heap_barrier_value(heap, owner, vm_value_cell(cell));
}

#endif
