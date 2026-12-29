/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree of the locked ranges that keep pages of one object: an AVL tree of
 * struct vm_lock_range ordered by the offset in the object, and among equal
 * offsets by the address of the record, where every node also keeps the
 * highest end (offset + counted) of its subtree.  It tells whether any range
 * covers an offset along one path from the root.
 *
 * It is a plain data structure: it takes no lock and knows nothing of
 * objects.  The offset and the counted bytes of a record must not change
 * while it is in a tree; a caller that changes them removes the record,
 * changes it and inserts it again under the same lock.
 *
 * Internal VM API: used only between the files in src/kern/vm/.  Its
 * compatibility is not guaranteed and it may change at any time.  None of
 * these declarations belongs in the public headers under include/kern.
 */

#ifndef KERN_VM_VM_LOCK_TREE_H
#define KERN_VM_VM_LOCK_TREE_H

#include "vm-lock-table.h"
#include <stdint.h>

/* A test build counts the nodes the search looks at. */
#ifdef VM_LOCK_TREE_COUNT_VISITS
extern unsigned long vm_lock_tree_visits;
#endif

/* Puts a record into the tree and returns the new root. */
struct vm_lock_range *
vm_lock_tree_insert(
	struct vm_lock_range *root,
	struct vm_lock_range *range);

/*
 * Takes a record out of the tree, empties its tree fields and returns the new
 * root; a record that is not in the tree stops the kernel.
 */
struct vm_lock_range *
vm_lock_tree_remove(
	struct vm_lock_range *root,
	struct vm_lock_range *range);

/* Tells whether a record of the tree covers the offset. */
int
vm_lock_tree_covers(
	const struct vm_lock_range *root,
	uint64_t offset);

#endif
