/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The references a heap's cells held at its last collection, kept for the
 * check of the write barrier (vm_heap_set_verify_edges).
 *
 * Each collection hands in every cell and the cells it refers to.  A cell
 * handed in twice that refers to a cell it did not refer to before was
 * written since, whatever the age of the cell stored: its card must say so.
 * The heap walks its cells and judges the cards (vm/heap.c); this file keeps
 * the references of the last walk and of the running one, and compares them.
 *
 * A walk's references lie in one array, each owner's together and in the
 * order of their addresses, and a table finds an owner's by its address.  A
 * walk that runs out of memory keeps nothing, so that the next one has
 * nothing to compare with and starts anew.
 */

#if !VM_HEAP_NEW

#include "vm/internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The places of the first table of owners, a power of two, and the first room for references. */
#define EDGES_OWNERS_MIN	1024U
#define EDGES_TARGETS_MIN	4096U

/*
 * The references of one owner: count targets from first on in the walk's
 * array.  A NULL owner is an empty place of the table.
 */
struct edges_owner {
	const struct vm_cell *owner;
	size_t first;
	size_t count;
};

/*
 * What one walk over the heap found: an open-addressing table of the owners
 * (capacity is a power of two) and the array of their targets.
 */
struct edges_walk {
	struct edges_owner *owners;
	size_t owner_count;
	size_t owner_capacity;
	const struct vm_cell **targets;
	size_t target_count;
	size_t target_capacity;
};

/*
 * The references of a heap: those of its last walk and of the running one,
 * where the targets of the owner being handed in start, and whether the
 * running walk ran out of memory.
 */
struct vm_heap_edges {
	struct edges_walk last;
	struct edges_walk running;
	size_t first;
	int failed;
};

static void edges_release(struct edges_walk *walk);
static int edges_grow_owners(struct edges_walk *walk);
static struct edges_owner *edges_place(const struct edges_walk *walk, const struct vm_cell *owner);
static int edges_order(const void *left, const void *right);

/*
 * Makes the record of a heap's references, empty.
 *
 * Reports NULL without memory.
 */
struct vm_heap_edges *
vm_heap_edges_create(
	void)
{
	struct vm_heap_edges *edges;

	/* No walk has run, so the first one has nothing to compare with. */
	edges = calloc(1, sizeof(*edges));
	if (edges == NULL)
		return NULL;

	/* Succeeded: the caller owns the record. */
	return edges;
}

/*
 * Frees a record of references (NULL is nothing to free).
 */
void
vm_heap_edges_destroy(
	struct vm_heap_edges *edges)
{
	/* A heap that is not checked has no record. */
	if (edges == NULL)
		return;

	/* Frees both walks and the record. */
	edges_release(&edges->last);
	edges_release(&edges->running);
	free(edges);
}

/*
 * Forgets both walks, so that the next one compares nothing.
 *
 * A heap whose cells may have moved asks for it: their addresses name other
 * cells than they did.
 */
void
vm_heap_edges_reset(
	struct vm_heap_edges *edges)
{
	/* Both walks go. */
	edges_release(&edges->last);
	edges_release(&edges->running);
	edges->failed = 0;
}

/*
 * Begins to hand in an owner: the targets added next are its own.
 */
void
vm_heap_edges_owner(
	struct vm_heap_edges *edges)
{
	/* They start at the end of the array. */
	edges->first = edges->running.target_count;
}

/*
 * Adds a cell the owner being handed in refers to.
 */
void
vm_heap_edges_add(
	struct vm_heap_edges *edges,
	const struct vm_cell *target)
{
	struct edges_walk *walk;
	const struct vm_cell **grown;
	size_t capacity;

	/* A walk that ran out of memory keeps nothing more. */
	if (edges->failed)
		return;

	/* Makes room for the target. */
	walk = &edges->running;
	if (walk->target_count == walk->target_capacity) {
		capacity = EDGES_TARGETS_MIN;
		if (walk->target_capacity != 0)
			capacity = walk->target_capacity * 2U;
		grown = realloc(walk->targets, capacity * sizeof(*grown));
		if (grown == NULL) {
			edges->failed = 1;
			return;
		}
		walk->targets = grown;
		walk->target_capacity = capacity;
	}

	/* The target joins its owner's. */
	walk->targets[walk->target_count] = target;
	walk->target_count++;
}

/*
 * Ends an owner: its targets are kept for the next walk and compared with
 * those of the last one.
 *
 * Gives in *gained the targets the owner did not have at the last walk, in
 * the order of their addresses, up to room of them, and reports how many it
 * gave.  An owner the last walk did not have gains nothing.
 */
size_t
vm_heap_edges_settle(
	struct vm_heap_edges *edges,
	const struct vm_cell *owner,
	const struct vm_cell **gained,
	size_t room)
{
	struct edges_walk *walk;
	struct edges_owner *place;
	const struct vm_cell **now;
	const struct vm_cell **before;
	size_t now_count;
	size_t before_count;
	size_t index;
	size_t at;
	size_t given;
	int error;

	/* A walk without memory has no targets to tell of. */
	if (edges->failed)
		return 0;

	/* Puts the owner's targets in the order of their addresses, a cell referred to twice twice. */
	walk = &edges->running;
	now_count = walk->target_count - edges->first;
	if (now_count > 1U)
		qsort(&walk->targets[edges->first], now_count, sizeof(walk->targets[0]), edges_order);

	/* Makes room for the owner in the table, which stays at most half full. */
	if (walk->owner_count >= walk->owner_capacity / 2U) {
		error = edges_grow_owners(walk);
		if (error != 0) {
			edges->failed = 1;
			return 0;
		}
	}

	/* The owner's place in the table. */
	place = edges_place(walk, owner);
	place->owner = owner;
	place->first = edges->first;
	place->count = now_count;
	walk->owner_count++;

	/* An owner made since the last walk has nothing to compare with. */
	if (edges->last.owner_capacity == 0)
		return 0;
	place = edges_place(&edges->last, owner);
	if (place->owner == NULL)
		return 0;

	/* Gives each target that is not among the earlier ones, both lists being in one order. */
	before_count = place->count;
	now = walk->targets + edges->first;
	before = edges->last.targets + place->first;
	at = 0;
	given = 0;
	for (index = 0; index < now_count && given < room; index++) {
		while (at < before_count && (uintptr_t)before[at] < (uintptr_t)now[index])
			at++;
		if (at < before_count && before[at] == now[index])
			continue;
		gained[given] = now[index];
		given++;
	}

	/* The count of the new targets. */
	return given;
}

/*
 * Ends a walk: what it found is what the next one compares with.
 */
void
vm_heap_edges_end(
	struct vm_heap_edges *edges)
{
	/* A walk without memory leaves nothing to compare with. */
	if (edges->failed) {
		vm_heap_edges_reset(edges);
		return;
	}

	/* The running walk takes the last one's place. */
	edges_release(&edges->last);
	edges->last = edges->running;
	memset(&edges->running, 0, sizeof(edges->running));
}

/* Frees what a walk found and leaves it empty. */
static void
edges_release(
	struct edges_walk *walk)
{
	/* The table and the array. */
	free(walk->owners);
	free(walk->targets);
	memset(walk, 0, sizeof(*walk));
}

/* Doubles a walk's table of owners (the first time, makes it); ENOMEM leaves it as it is. */
static int
edges_grow_owners(
	struct edges_walk *walk)
{
	struct edges_walk grown;
	struct edges_owner *place;
	size_t index;

	/* The larger table, empty. */
	grown = *walk;
	grown.owner_capacity = EDGES_OWNERS_MIN;
	if (walk->owner_capacity != 0)
		grown.owner_capacity = walk->owner_capacity * 2U;
	grown.owners = calloc(grown.owner_capacity, sizeof(*grown.owners));
	if (grown.owners == NULL)
		return ENOMEM;

	/* Each owner finds its place there. */
	for (index = 0; index < walk->owner_capacity; index++) {
		if (walk->owners[index].owner == NULL)
			continue;
		place = edges_place(&grown, walk->owners[index].owner);
		*place = walk->owners[index];
	}

	/* Succeeded: the larger table takes the old one's place. */
	free(walk->owners);
	*walk = grown;
	return 0;
}

/* Finds an owner's place in a walk's table, or the empty place where it would go (the table is never full). */
static struct edges_owner *
edges_place(
	const struct edges_walk *walk,
	const struct vm_cell *owner)
{
	uint64_t bits;
	size_t slot;

	/* Spreads the address, whose low bits are the cell alignment's, over the table. */
	bits = (uint64_t)((uintptr_t)owner / VM_CELL_ALIGN) * 0x9E3779B97F4A7C15ULL;
	slot = (size_t)(bits >> 32) & (walk->owner_capacity - 1U);

	/* Probes the places one after the other from there. */
	while (walk->owners[slot].owner != NULL && walk->owners[slot].owner != owner)
		slot = (slot + 1U) & (walk->owner_capacity - 1U);

	/* The owner's place, or the empty one. */
	return &walk->owners[slot];
}

/* Compares two targets by their addresses, for qsort. */
static int
edges_order(
	const void *left,
	const void *right)
{
	uintptr_t left_address;
	uintptr_t right_address;

	/* The addresses the two places hold. */
	left_address = (uintptr_t)*(const struct vm_cell *const *)left;
	right_address = (uintptr_t)*(const struct vm_cell *const *)right;

	/* The lower one comes first. */
	if (left_address < right_address)
		return -1;
	if (left_address > right_address)
		return 1;

	/* The same cell. */
	return 0;
}

#endif
