/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AVL tree of the locked ranges of an object, ordered by (offset, record
 * address), with the highest end of each subtree kept at its root.  See
 * vm-lock-tree.h.
 */

#include "vm-lock-tree.h"
#include <hal/hal.h>
#include <kern/kcrt.h>

#ifdef VM_LOCK_TREE_COUNT_VISITS
/*
 * How many nodes the covering searches have looked at.
 *
 * Only a test build has it; the test reads and clears it.
 */
unsigned long vm_lock_tree_visits;
#endif

static unsigned lock_tree_height(const struct vm_lock_range *node);
static int lock_tree_before(const struct vm_lock_range *first, const struct vm_lock_range *second);
static void lock_tree_update(struct vm_lock_range *node);
static struct vm_lock_range *lock_tree_rotate_left(struct vm_lock_range *node);
static struct vm_lock_range *lock_tree_rotate_right(struct vm_lock_range *node);
static struct vm_lock_range *lock_tree_balance(struct vm_lock_range *node);
static struct vm_lock_range *lock_tree_insert(struct vm_lock_range *root, struct vm_lock_range *range);
static struct vm_lock_range *lock_tree_extract_min(struct vm_lock_range *root, struct vm_lock_range **minimum);
static struct vm_lock_range *lock_tree_remove(struct vm_lock_range *root, struct vm_lock_range *range);

/*
 * Puts a record into a tree of locked ranges.
 *
 * The record is made a leaf first, so what its tree fields held does not
 * matter.
 */
struct vm_lock_range *
vm_lock_tree_insert(
	struct vm_lock_range *root,
	struct vm_lock_range *range)
{
	/* Starts with an independent leaf of its own height and end. */
	range->tree_left = NULL;
	range->tree_right = NULL;
	lock_tree_update(range);

	/* Links the leaf below the node the order puts it under. */
	root = lock_tree_insert(root, range);

	/* Succeeded: the tree holds the record. */
	return root;
}

/*
 * Takes a record out of a tree of locked ranges.
 */
struct vm_lock_range *
vm_lock_tree_remove(
	struct vm_lock_range *root,
	struct vm_lock_range *range)
{
	/* Unlinks the record and rebalances the path to it. */
	root = lock_tree_remove(root, range);

	/* Leaves no link behind that could reach back into the tree. */
	range->tree_left = NULL;
	range->tree_right = NULL;
	range->tree_end = 0;
	range->tree_height = 0;

	/* Succeeded: the tree no longer holds the record. */
	return root;
}

/*
 * Tells whether a record of a tree of locked ranges covers an offset.
 *
 * One path is enough.  Where the left subtree reaches past the offset but none
 * of its records covers it, that record starts after the offset, and so do the
 * node and every record to the right of it, which cannot cover it either.
 */
int
vm_lock_tree_covers(
	const struct vm_lock_range *root,
	uint64_t offset)
{
	const struct vm_lock_range *node;

	/* Descends from the root until a record covers the offset. */
	for (node = root;
	     node != NULL;) {
#ifdef VM_LOCK_TREE_COUNT_VISITS
		/* Counts the node for the test of the search's length. */
		vm_lock_tree_visits++;
#endif

		/* This record covers the offset from its own offset to its end. */
		if (offset >= node->offset && offset < node->offset + node->counted)
			return 1;

		/* Goes left when something there reaches past the offset. */
		if (node->tree_left != NULL && node->tree_left->tree_end > offset)
			node = node->tree_left;
		else
			node = node->tree_right;
	}

	/* No record covers the offset. */
	return 0;
}

/* Reports the empty subtree height without dereferencing a missing child. */
static unsigned
lock_tree_height(
	const struct vm_lock_range *node)
{
	/* An empty subtree has no height. */
	if (node == NULL)
		return 0;

	/* The height the node was last given. */
	return node->tree_height;
}

/* Tells whether a record comes before another: by offset, then by address. */
static int
lock_tree_before(
	const struct vm_lock_range *first,
	const struct vm_lock_range *second)
{
	/* The lower offset comes first. */
	if (first->offset < second->offset)
		return 1;
	if (first->offset > second->offset)
		return 0;

	/* Many processes keep the same offset, so the address decides. */
	if ((uintptr_t)first < (uintptr_t)second)
		return 1;

	/* The record is the second or comes after it. */
	return 0;
}

/* Refreshes the height and the highest end of a node after its children change. */
static void
lock_tree_update(
	struct vm_lock_range *node)
{
	uint64_t end;
	unsigned left;
	unsigned right;

	/* Derives the height from already balanced child subtrees. */
	left = lock_tree_height(node->tree_left);
	right = lock_tree_height(node->tree_right);
	node->tree_height = 1U + (left > right ? left : right);

	/* Starts from the node's own end. */
	end = node->offset + node->counted;

	/* The left subtree may reach further. */
	if (node->tree_left != NULL && node->tree_left->tree_end > end)
		end = node->tree_left->tree_end;

	/* The right subtree may reach further. */
	if (node->tree_right != NULL && node->tree_right->tree_end > end)
		end = node->tree_right->tree_end;

	node->tree_end = end;
}

/* Rotates a right-heavy subtree without changing record identity. */
static struct vm_lock_range *
lock_tree_rotate_left(
	struct vm_lock_range *node)
{
	struct vm_lock_range *root;

	/* Transfers the middle subtree to the node that goes down. */
	root = node->tree_right;
	node->tree_right = root->tree_left;
	root->tree_left = node;

	/* The lowered node first: the new root reads what it now holds. */
	lock_tree_update(node);
	lock_tree_update(root);

	/* The new root of the subtree. */
	return root;
}

/* Rotates a left-heavy subtree without changing record identity. */
static struct vm_lock_range *
lock_tree_rotate_right(
	struct vm_lock_range *node)
{
	struct vm_lock_range *root;

	/* Transfers the middle subtree to the node that goes down. */
	root = node->tree_left;
	node->tree_left = root->tree_right;
	root->tree_right = node;

	/* The lowered node first: the new root reads what it now holds. */
	lock_tree_update(node);
	lock_tree_update(root);

	/* The new root of the subtree. */
	return root;
}

/* Restores the AVL height bound after one insertion or removal. */
static struct vm_lock_range *
lock_tree_balance(
	struct vm_lock_range *node)
{
	unsigned left;
	unsigned right;
	unsigned inner;
	unsigned outer;

	/* Measures the changed children before choosing a rotation. */
	lock_tree_update(node);
	left = lock_tree_height(node->tree_left);
	right = lock_tree_height(node->tree_right);

	/* Corrects a left-heavy or right-heavy subtree. */
	if (left > right + 1U) {
		/* The inner-heavy case turns into the outer-heavy one first. */
		inner = lock_tree_height(node->tree_left->tree_right);
		outer = lock_tree_height(node->tree_left->tree_left);
		if (inner > outer)
			node->tree_left = lock_tree_rotate_left(node->tree_left);

		/* Rotates right, which lifts the left child into this place. */
		node = lock_tree_rotate_right(node);
	} else if (right > left + 1U) {
		/* The mirror of the inner-heavy case. */
		inner = lock_tree_height(node->tree_right->tree_left);
		outer = lock_tree_height(node->tree_right->tree_right);
		if (inner > outer)
			node->tree_right = lock_tree_rotate_right(node->tree_right);

		/* Rotates left, which lifts the right child into this place. */
		node = lock_tree_rotate_left(node);
	}

	/* The balanced subtree root for the parent. */
	return node;
}

/* Inserts one leaf below the node the order puts it under. */
static struct vm_lock_range *
lock_tree_insert(
	struct vm_lock_range *root,
	struct vm_lock_range *range)
{
	int before;

	/* The leaf becomes the subtree where there was none. */
	if (root == NULL)
		return range;

	/* A record is in a tree once. */
	if (root == range)
		HAL_FATAL("duplicate VM lock tree record");

	/* Descends through one subtree. */
	before = lock_tree_before(range, root);
	if (before)
		root->tree_left = lock_tree_insert(root->tree_left, range);
	else
		root->tree_right = lock_tree_insert(root->tree_right, range);

	/* Repairs heights and ends on the way back. */
	root = lock_tree_balance(root);

	/* Succeeded: the subtree holds the record. */
	return root;
}

/* Extracts the first node itself and returns what is left of the subtree. */
static struct vm_lock_range *
lock_tree_extract_min(
	struct vm_lock_range *root,
	struct vm_lock_range **minimum)
{
	/* The first node is replaced by its right subtree. */
	if (root->tree_left == NULL) {
		*minimum = root;
		return root->tree_right;
	}

	/* Repairs the ancestors after unlinking the node. */
	root->tree_left = lock_tree_extract_min(root->tree_left, minimum);
	root = lock_tree_balance(root);

	/* The subtree without the node. */
	return root;
}

/* Removes the exact record from a subtree. */
static struct vm_lock_range *
lock_tree_remove(
	struct vm_lock_range *root,
	struct vm_lock_range *range)
{
	struct vm_lock_range *successor;
	struct vm_lock_range *right;
	int before;

	/* A record that is not in the tree is a bookkeeping error. */
	if (root == NULL)
		HAL_FATAL("missing VM lock tree record");

	/* Finds the record, or takes it out of this node. */
	if (root != range) {
		before = lock_tree_before(range, root);
		if (before)
			root->tree_left = lock_tree_remove(root->tree_left, range);
		else
			root->tree_right = lock_tree_remove(root->tree_right, range);
	} else {
		/* A node with at most one child is replaced by that child. */
		if (root->tree_left == NULL)
			return root->tree_right;
		if (root->tree_right == NULL)
			return root->tree_left;

		/* Otherwise the next record in order takes the node's place. */
		right = lock_tree_extract_min(root->tree_right, &successor);
		successor->tree_left = root->tree_left;
		successor->tree_right = right;
		root = successor;
	}

	/* Repairs heights and ends on the way back. */
	root = lock_tree_balance(root);

	/* Succeeded: the subtree no longer holds the record. */
	return root;
}
