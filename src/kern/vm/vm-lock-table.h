/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the locked ranges of an address space (struct vm_lock_table
 * of struct vmspace): ranges sorted by address that never overlap, each with
 * what one of its pages is booked as.  The table takes no lock of its own
 * and knows nothing of the commit accounting; its callers do both.  A record
 * that keeps pages of an object gives them up through the object, which takes
 * the object lock (object-internal.h).
 *
 * Internal VM API: used only between the files in src/kern/vm/.  Its
 * compatibility is not guaranteed and it may change at any time.  None of
 * these declarations belongs in the public headers under include/kern.
 */

#ifndef KERN_VM_VM_LOCK_TABLE_H
#define KERN_VM_VM_LOCK_TABLE_H

#include "kern/vmspace.h"
#include <stddef.h>
#include <stdint.h>

/* A locked range may keep the pages of an object, which the table only names. */
struct vm_object;

/* The most ranges one table holds; a split at that number may add one. */
#define VM_LOCK_RANGES_MAX	65536U

/* Added by an mlock that has not finished. */
#define VM_LOCK_RANGE_PENDING	0x1U

/*
 * One locked range of whole pages.  A table owns the records it holds, which
 * come from kern_calloc().
 */
struct vm_lock_range {
	uintptr_t start;
	size_t size;
	unsigned flags;
	unsigned charge;		/* pinned pages booked per page: 1 or 2 */
	unsigned anon;			/* of those, already in the anonymous book: 0 or 1 */
	struct vm_lock_range *next;	/* links records that are not in a table */

	/*
	 * The pages of an object the range keeps.  A record that has counted
	 * any is in the object's tree (vm-lock-tree.h), and all the fields
	 * below are written under the object's lock.
	 */
	struct vm_object *object;	/* whose pages it keeps, or NULL */
	uint64_t offset;		/* of its first page in the object */
	uint64_t counted;		/* bytes from the offset that are kept so far */
	struct vm_lock_range *tree_left;	/* the object's tree */
	struct vm_lock_range *tree_right;
	uint64_t tree_end;		/* the highest end in the subtree */
	unsigned tree_height;
};

/* What ranges are booked as: the sums over their pages. */
struct vm_lock_charge {
	uint64_t pages;			/* sum of pages * charge */
	uint64_t anon;			/* sum of pages * anon */
};

/* The first range that ends past the address, or NULL. */
struct vm_lock_range *
vm_lock_table_from(
	const struct vm_lock_table *table,
	uintptr_t address);

/* Tells whether a range holds the address. */
int
vm_lock_table_covers(
	const struct vm_lock_table *table,
	uintptr_t address);

/* Makes room for more records; ENOMEM changes nothing. */
int
vm_lock_table_room(
	struct vm_lock_table *table,
	size_t more);

/*
 * Puts records into the table, linked in falling address order (a single
 * record is a list of one).  The caller made room; an overlap stops the
 * kernel.
 */
void
vm_lock_table_insert(
	struct vm_lock_table *table,
	struct vm_lock_range *records);

/* Whether one range holds [start, end) with something left on both sides. */
int
vm_lock_table_splits(
	const struct vm_lock_table *table,
	uintptr_t start,
	uintptr_t end);

/*
 * Takes [start, end) out of the table, only the pending ranges when pending
 * is set, and adds what they booked to *freed.  A range cut in two takes the
 * record *spare for its second part and leaves *spare NULL; the caller made
 * room for it.
 */
void
vm_lock_table_remove(
	struct vm_lock_table *table,
	uintptr_t start,
	uintptr_t end,
	int pending,
	struct vm_lock_range **spare,
	struct vm_lock_charge *freed);

/* Takes the pending mark off the ranges of [start, end) and merges them with their neighbours. */
void
vm_lock_table_settle(
	struct vm_lock_table *table,
	uintptr_t start,
	uintptr_t end);

#endif
