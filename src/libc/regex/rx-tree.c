/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree a pattern is parsed into, and the expansion of repetitions.
 */

#include "src/libc/regex/rx-tree.h"

#include <stdlib.h>
#include <string.h>

/* How many places the list of nodes, the list of children of a node and the array of sets start with. */
#define TREE_NODE_ROOM_FIRST 16U
#define TREE_CHILD_ROOM_FIRST 2U
#define TREE_SET_ROOM_FIRST 4U

/* The most copies of the body one repetition makes: min + 1 for no limit, else max (at most 255). */
#define REPEAT_COPIES_MAX 256

/* The flags of a node that a copy takes over from the node it copies. */
#define NODE_COPIED_FLAGS (ZED_RX_NODE_MINIMAL | ZED_RX_NODE_ITERATION | \
			   ZED_RX_NODE_NO_NEWLINE | ZED_RX_NODE_ICASE | \
			   ZED_RX_NODE_TAIL)

/* What __zed_rx_tree_finish works out from the children of a node. */
#define NODE_HAS_FLAGS (ZED_RX_NODE_HAS_GROUP | ZED_RX_NODE_HAS_BACKREF | \
			ZED_RX_NODE_HAS_MINIMAL)

/* The highest group number a back reference can name. */
#define REFERENCE_GROUP_MAX 9

/* The kinds of leaf that bundle_children joins, one bit per kind. */
#define JOINED_KINDS ((1U << ZED_RX_CHAR) | (1U << ZED_RX_ANY) | \
		      (1U << ZED_RX_SET) | (1U << ZED_RX_ASSERT))

/*
 * One step of the walk that finishes a tree: a node and the index of the
 * child to visit next.  The walk keeps its own stack, so the depth of a tree
 * costs memory and not the call stack.
 */
struct finish_frame {
	struct zed_rx_node *node;
	size_t next;
};

static int node_grow_children(struct zed_rx_node *parent);
static void collect_referenced(struct zed_rx_tree *tree, struct finish_frame *stack);
static int finish_node(struct zed_rx_tree *tree, struct zed_rx_node *node);
static int bundle_children(struct zed_rx_tree *tree, struct zed_rx_node *node);
static int node_is_linear(const struct zed_rx_node *node);
static struct zed_rx_node *optional_chain(struct zed_rx_tree *tree, struct zed_rx_node **copy, int min, int max, int minimal);

/*
 * Makes an empty tree.
 */
void
__zed_rx_tree_init(struct zed_rx_tree *tree, int cflags)
{
	/* Starts with no node, no set, no root and no group. */
	memset(tree, 0, sizeof *tree);

	/* Remembers the flags regcomp was given. */
	tree->cflags = cflags;
}

/*
 * Makes a node of a kind with no children and puts it in the tree's list.
 *
 * Returns NULL when memory runs out or the tree already holds the most nodes
 * an expression may have.
 */
struct zed_rx_node *
__zed_rx_node_new(struct zed_rx_tree *tree, enum zed_rx_kind kind)
{
	struct zed_rx_node *node;
	struct zed_rx_node **list;
	size_t room;

	/* Refuses a tree that already has as many nodes as an expression may have. */
	if (tree->node_count >= ZED_RX_NODES_MAX)
		return NULL;

	/* Allocates the node, all zero. */
	node = calloc(1, sizeof *node);
	if (node == NULL)
		return NULL;

	/* Starts the node as a childless node of the kind that is part of no program. */
	node->kind = kind;
	node->forward_entry = ZED_RX_NO_PROGRAM;
	node->forward_exit = ZED_RX_NO_PROGRAM;
	node->backward_entry = ZED_RX_NO_PROGRAM;
	node->backward_exit = ZED_RX_NO_PROGRAM;

	/* Makes room in the list of nodes when it is full: twice as many places as before. */
	if (tree->node_count == tree->node_room) {
		if (tree->node_room == 0) {
			room = TREE_NODE_ROOM_FIRST;
		} else {
			room = tree->node_room * 2;
		}

		/* Gives the node up when the list is too long to be sized. */
		if (room > SIZE_MAX / sizeof *list) {
			free(node);
			return NULL;
		}

		/* Grows the list; the old one stays when this fails. */
		list = realloc(tree->node, room * sizeof *list);
		if (list == NULL) {
			free(node);
			return NULL;
		}

		tree->node = list;
		tree->node_room = room;
	}

	/* Puts the node in the list; its place in the list is its number. */
	node->index = tree->node_count;
	tree->node[tree->node_count] = node;
	tree->node_count++;

	/* Succeeded: the tree owns the node. */
	return node;
}

/*
 * Appends a child to a node.
 */
int
__zed_rx_node_add_child(struct zed_rx_node *parent, struct zed_rx_node *child)
{
	int status;

	/* Makes room for one more child when the list is full. */
	if (parent->child_count == parent->child_room) {
		status = node_grow_children(parent);
		if (status != REG_OK)
			return status;
	}

	/* Puts the child last. */
	parent->child[parent->child_count] = child;
	parent->child_count++;

	/* Succeeded: the child is the last of the parent. */
	return REG_OK;
}

/*
 * Moves a finished set into the tree and stores the number it has there.
 */
int
__zed_rx_tree_add_set(struct zed_rx_tree *tree, struct zed_rx_set *set,
		size_t *number)
{
	struct zed_rx_set *list;
	size_t room;

	/* Makes room for one more set when the array is full: twice as many places as before. */
	if (tree->set_count == tree->set_room) {
		if (tree->set_room == 0) {
			room = TREE_SET_ROOM_FIRST;
		} else {
			room = tree->set_room * 2;
		}

		/* Gives the set up when the array is too long to be sized. */
		if (room > SIZE_MAX / sizeof *list) {
			__zed_rx_set_free(set);
			return REG_ESPACE;
		}

		/* Grows the array; the old one stays when this fails. */
		list = realloc(tree->set, room * sizeof *list);
		if (list == NULL) {
			__zed_rx_set_free(set);
			return REG_ESPACE;
		}

		tree->set = list;
		tree->set_room = room;
	}

	/* Moves the set into the array; what the caller holds is then an empty set. */
	*number = tree->set_count;
	tree->set[tree->set_count] = *set;
	tree->set_count++;
	__zed_rx_set_init(set, 0);

	/* Succeeded: the tree owns the ranges and classes of the set. */
	return REG_OK;
}

/*
 * Copies a node and everything under it.
 *
 * The copy keeps the kind, the code, the value and the flags the parser sets
 * (MINIMAL, ITERATION, NO_NEWLINE, ICASE, TAIL); what __zed_rx_tree_finish and
 * the program builder set is left for them to set again.
 */
struct zed_rx_node *
__zed_rx_node_copy(struct zed_rx_tree *tree, const struct zed_rx_node *node)
{
	struct zed_rx_node *copy;
	struct zed_rx_node *child_copy;
	size_t i;
	int status;

	/* Makes the new node; it is in the tree's list from now on, so a failure below leaks nothing. */
	copy = __zed_rx_node_new(tree, node->kind);
	if (copy == NULL)
		return NULL;

	/* Takes over what the node itself says. */
	copy->flags = node->flags & NODE_COPIED_FLAGS;
	copy->code = node->code;
	copy->value = node->value;

	/* Copies each child in order and puts the copy under the new node. */
	for (i = 0;
	     i < node->child_count;
	     i++) {
		child_copy = __zed_rx_node_copy(tree, node->child[i]);
		if (child_copy == NULL)
			return NULL;

		status = __zed_rx_node_add_child(copy, child_copy);
		if (status != REG_OK)
			return NULL;
	}

	/* Succeeded: the copy is complete. */
	return copy;
}

/*
 * Expands the repetition body{min,max} in the tree.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.6 (an interval expression
 * repeats the preceding atom at least min and at most max times) and XBD
 * 9.4.6 (the same for ERE).  Writing the repetition out as min copies and
 * then max - min nested optional copies, or one star, is the matcher's own
 * rule for where a subexpression of a repetition matches.
 */
struct zed_rx_node *
__zed_rx_repeat(struct zed_rx_tree *tree, struct zed_rx_node *body, int min,
		int max, int minimal)
{
	struct zed_rx_node *copy[REPEAT_COPIES_MAX];
	struct zed_rx_node *tail;
	struct zed_rx_node *result;
	int total;
	int i;
	int status;
	int whole_minimal;

	/* Refuses counts the parser never gives. */
	if (min < 0 || min > 255)
		return NULL;
	if (max != -1 && (max < min || max > 255))
		return NULL;

	/* A repetition at most 0 times is the empty string; the body stays in the tree's list and is freed with it. */
	if (max == 0) {
		result = __zed_rx_node_new(tree, ZED_RX_EMPTY);
		return result;
	}

	/* The body is needed min times, and once more for the star, or once for each optional copy. */
	if (max == -1) {
		total = min + 1;
	} else {
		total = max;
	}

	/* Makes every copy of the body; the body itself is the first. */
	copy[0] = body;
	for (i = 1;
	     i < total;
	     i++) {
		copy[i] = __zed_rx_node_copy(tree, body);
		if (copy[i] == NULL)
			return NULL;
	}

	/* Marks each copy as one time of the repetition, so the groups in it are cleared when it takes part. */
	for (i = 0;
	     i < total;
	     i++)
		copy[i]->flags |= ZED_RX_NODE_ITERATION;

	/* Nothing follows the required copies when the count is fixed. */
	tail = NULL;

	/* With no limit, one star over the last copy follows the required ones. */
	if (max == -1) {
		tail = __zed_rx_node_new(tree, ZED_RX_STAR);
		if (tail == NULL)
			return NULL;

		status = __zed_rx_node_add_child(tail, copy[min]);
		if (status != REG_OK)
			return NULL;

		/* A star that prefers fewer times is marked. */
		if (minimal)
			tail->flags |= ZED_RX_NODE_MINIMAL;

		/* With a required copy before it, the star adds no empty time. */
		if (min > 0)
			tail->flags |= ZED_RX_NODE_TAIL;
	}

	/* A limit above the required count: the optional copies follow them. */
	if (max > min) {
		tail = optional_chain(tree, copy, min, max, minimal);
		if (tail == NULL)
			return NULL;
	}

	/* Only the tail: there is no required copy. */
	if (min == 0)
		return tail;

	/*
	 * One required copy and nothing after it needs no concatenation.  A
	 * minimal one over an OPT or a STAR gets one all the same: the mark on
	 * such a node would also say how it takes its times, and the body is to
	 * take them as an ordinary repetition does.
	 */
	if (min == 1 && tail == NULL &&
	    (minimal == 0 || (body->kind != ZED_RX_OPT && body->kind != ZED_RX_STAR))) {
		result = copy[0];
	} else {
		/* Makes the concatenation of the required copies and the tail. */
		result = __zed_rx_node_new(tree, ZED_RX_CAT);
		if (result == NULL)
			return NULL;

		for (i = 0;
		     i < min;
		     i++) {
			status = __zed_rx_node_add_child(result, copy[i]);
			if (status != REG_OK)
				return NULL;
		}

		if (tail != NULL) {
			status = __zed_rx_node_add_child(result, tail);
			if (status != REG_OK)
				return NULL;
		}
	}

	/* A minimal repetition ends as early as it can as a whole, so the node of the whole is marked too. */
	whole_minimal = minimal;

	/* A fixed count of a body that can match one length only leaves nothing to prefer. */
	if (max == min) {
		switch (body->kind) {
		case ZED_RX_EMPTY:
		case ZED_RX_CHAR:
		case ZED_RX_ANY:
		case ZED_RX_SET:
		case ZED_RX_ASSERT:
		case ZED_RX_BACKREF:
			whole_minimal = 0;
			break;
		default:
			break;
		}
	}

	/* The mark is set after the copies are made, so no copy takes it over. */
	if (whole_minimal)
		result->flags |= ZED_RX_NODE_MINIMAL;

	/* Succeeded: the repetition is expanded. */
	return result;
}

/*
 * Sets what each node says about the groups, the back references and the
 * minimal repetitions under it, which nodes the search for back references has
 * to go into, and joins the runs of character and assertion leaves of a
 * concatenation.
 */
int
__zed_rx_tree_finish(struct zed_rx_tree *tree)
{
	struct finish_frame *stack;
	struct finish_frame *frame;
	struct zed_rx_node *node;
	struct zed_rx_node *child;
	size_t depth;
	int status;

	/* Starts the facts about the whole expression as none. */
	tree->has_backref = 0;
	tree->has_minimal = 0;
	tree->referenced = 0;

	/* An expression not parsed yet has nothing to finish. */
	if (tree->root == NULL)
		return REG_OK;

	/* Refuses a stack too large to be sized; a path is never longer than the number of nodes. */
	if (tree->node_count > SIZE_MAX / sizeof *stack)
		return REG_ESPACE;

	/* Makes the stack of the walk. */
	stack = malloc(tree->node_count * sizeof *stack);
	if (stack == NULL)
		return REG_ESPACE;

	/* Finds the groups the back references name before any node is marked, as a group comes before its reference. */
	collect_referenced(tree, stack);

	/* Starts the walk at the root. */
	stack[0].node = tree->root;
	stack[0].next = 0;
	depth = 1;

	/* Walks the tree, finishing a node after all of its children. */
	while (depth > 0) {
		frame = &stack[depth - 1];
		node = frame->node;

		/* Goes down to the next child that is not visited. */
		if (frame->next < node->child_count) {
			child = node->child[frame->next];
			frame->next++;
			stack[depth].node = child;
			stack[depth].next = 0;
			depth++;
			continue;
		}

		/* All the children are finished, so the node can be. */
		depth--;
		status = finish_node(tree, node);
		if (status != REG_OK) {
			free(stack);
			return status;
		}
	}

	free(stack);

	/* Records for the whole expression what the root says. */
	if ((tree->root->flags & ZED_RX_NODE_HAS_BACKREF) != 0)
		tree->has_backref = 1;
	if ((tree->root->flags & ZED_RX_NODE_HAS_MINIMAL) != 0)
		tree->has_minimal = 1;

	/* Succeeded: every node says what it holds. */
	return REG_OK;
}

/*
 * Frees every node and set of the tree; the tree is then empty.
 */
void
__zed_rx_tree_free(struct zed_rx_tree *tree)
{
	size_t i;

	/* Frees each node with its list of children, then the list of nodes. */
	for (i = 0;
	     i < tree->node_count;
	     i++) {
		free(tree->node[i]->child);
		free(tree->node[i]);
	}
	free(tree->node);

	/* Frees the ranges and classes of each set, then the array of sets. */
	for (i = 0;
	     i < tree->set_count;
	     i++)
		__zed_rx_set_free(&tree->set[i]);
	free(tree->set);

	/* Leaves nothing behind, so that a second call finds nothing to free. */
	memset(tree, 0, sizeof *tree);
}

/*
 * Doubles the room for the children of a node.
 */
static int
node_grow_children(struct zed_rx_node *parent)
{
	struct zed_rx_node **list;
	size_t room;

	/* Chooses the new size: twice the old one. */
	if (parent->child_room == 0) {
		room = TREE_CHILD_ROOM_FIRST;
	} else {
		room = parent->child_room * 2;
	}

	/* Refuses a list too long to be sized. */
	if (room > SIZE_MAX / sizeof *list)
		return REG_ESPACE;

	/* Grows the list; the old one stays when this fails. */
	list = realloc(parent->child, room * sizeof *list);
	if (list == NULL)
		return REG_ESPACE;

	parent->child = list;
	parent->child_room = room;

	/* Succeeded: there is room for another child. */
	return REG_OK;
}

/*
 * Records in the tree which groups the back references reachable from the root
 * name.  stack has room for a path through every node.  Only the groups 1 to 9
 * can be named.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.6.
 */
static void
collect_referenced(struct zed_rx_tree *tree, struct finish_frame *stack)
{
	struct finish_frame *frame;
	struct zed_rx_node *node;
	struct zed_rx_node *child;
	size_t depth;

	/* Starts the walk at the root. */
	stack[0].node = tree->root;
	stack[0].next = 0;
	depth = 1;

	/* Walks the tree; a node that is reached by no path from the root, as in R{0}, is not seen. */
	while (depth > 0) {
		frame = &stack[depth - 1];
		node = frame->node;

		/* Goes down to the next child that is not visited. */
		if (frame->next < node->child_count) {
			child = node->child[frame->next];
			frame->next++;
			stack[depth].node = child;
			stack[depth].next = 0;
			depth++;
			continue;
		}

		/* All the children are visited, so the walk goes back up. */
		depth--;

		/* A back reference names a group, which the search then has to remember. */
		if (node->kind == ZED_RX_BACKREF && node->value <= REFERENCE_GROUP_MAX)
			tree->referenced |= 1U << node->value;
	}
}

/*
 * Works out what a node holds from its children (which are finished), and
 * joins the runs of character and assertion leaves of a concatenation that the
 * resolver splits.
 *
 * A node is LIVE when a back reference or a group that a back reference names
 * is in it: the search for back references goes into such a node and takes the
 * ends of any other node as they are.  tree->referenced must be worked out.
 *
 * Procedure referenced: POSIX.1-2024 XSH regcomp (subexpression i starts at
 * the i-th open parenthesis), so the groups under a node are the numbers from
 * the lowest to the highest of its subtree.
 */
static int
finish_node(struct zed_rx_tree *tree, struct zed_rx_node *node)
{
	struct zed_rx_node *child;
	size_t low;
	size_t high;
	size_t i;
	int linear;
	int status;

	/* Forgets what an earlier call said. */
	node->flags &= ~(NODE_HAS_FLAGS | ZED_RX_NODE_RESOLVE | ZED_RX_NODE_LIVE | ZED_RX_NODE_LINEAR);

	/* The groups under the node are low .. high - 1; the range is empty when low equals high. */
	low = 0;
	high = 0;

	/* A group is itself a group, and its own number is part of its range. */
	if (node->kind == ZED_RX_GROUP) {
		node->flags |= ZED_RX_NODE_HAS_GROUP;
		low = node->value;
		high = node->value + 1;
	}

	/* A back reference is what the search for references is needed for. */
	if (node->kind == ZED_RX_BACKREF)
		node->flags |= ZED_RX_NODE_HAS_BACKREF | ZED_RX_NODE_LIVE;

	/* A group that a back reference names is one the search has to go into; only the low group numbers can be named. */
	if (node->kind == ZED_RX_GROUP && node->value <= REFERENCE_GROUP_MAX) {
		/* The bit of this group is set when some back reference names it. */
		if ((tree->referenced & (1U << node->value)) != 0)
			node->flags |= ZED_RX_NODE_LIVE;
	}

	/* A repetition that prefers the shorter match is itself a minimal one. */
	if ((node->flags & ZED_RX_NODE_MINIMAL) != 0)
		node->flags |= ZED_RX_NODE_HAS_MINIMAL;

	/* Takes in what each child holds, and widens the range of groups to cover the children's. */
	for (i = 0;
	     i < node->child_count;
	     i++) {
		child = node->child[i];
		node->flags |= child->flags & (NODE_HAS_FLAGS | ZED_RX_NODE_LIVE);

		/* A child with no group adds nothing to the range. */
		if (child->group_high <= child->group_low)
			continue;

		/* The first group of the node starts the range; later ones widen it. */
		if (high <= low) {
			low = child->group_low;
			high = child->group_high;
			continue;
		}

		if (child->group_low < low)
			low = child->group_low;
		if (child->group_high > high)
			high = child->group_high;
	}

	/* A node with no group has the empty range 0 .. 0. */
	if (high <= low) {
		low = 0;
		high = 0;
	}

	node->group_low = low;
	node->group_high = high;

	/* The resolver splits a node that holds a group, a back reference or a minimal repetition. */
	if ((node->flags & NODE_HAS_FLAGS) != 0)
		node->flags |= ZED_RX_NODE_RESOLVE;

	/* Marks a node whose preferred end is the lowest one; the children say it of themselves. */
	linear = node_is_linear(node);
	if (linear != 0)
		node->flags |= ZED_RX_NODE_LINEAR;

	/* Joins the leaves of a concatenation the resolver splits, so that a long literal is one leaf. */
	if (node->kind == ZED_RX_CAT && (node->flags & ZED_RX_NODE_RESOLVE) != 0) {
		status = bundle_children(tree, node);
		if (status != REG_OK)
			return status;
	}

	/* Succeeded: the node is finished. */
	return REG_OK;
}

/*
 * Tells whether the only choices in a node are minimal repetitions of one
 * character, so that the end the rules prefer is the lowest one from which the
 * rest can go on.  The children of the node have been told already.
 */
static int
node_is_linear(const struct zed_rx_node *node)
{
	const struct zed_rx_node *once;
	const struct zed_rx_node *rest;
	size_t i;

	/* A node of one character or none ends in one way. */
	switch (node->kind) {
	case ZED_RX_EMPTY:
	case ZED_RX_CHAR:
	case ZED_RX_ANY:
	case ZED_RX_SET:
	case ZED_RX_ASSERT:
		return 1;
	case ZED_RX_GROUP:
	case ZED_RX_CAT:
		/* A group or a concatenation has only the choices of its children. */
		for (i = 0;
		     i < node->child_count;
		     i++) {
			if ((node->child[i]->flags & ZED_RX_NODE_LINEAR) == 0)
				return 0;
		}
		return 1;
	case ZED_RX_STAR:
	case ZED_RX_OPT:
		break;
	default:
		return 0;
	}

	/* A repetition that takes all it can prefers the highest end. */
	if ((node->flags & ZED_RX_NODE_MINIMAL) == 0)
		return 0;

	/* The one time of a repetition: the child of a STAR or of the last OPT of a chain, or the first of a link. */
	once = node->child[0];
	rest = NULL;
	if (node->kind == ZED_RX_OPT && once->kind == ZED_RX_CAT && (once->flags & ZED_RX_NODE_ITERATION) == 0) {
		rest = once->child[1];
		once = once->child[0];
	}

	/* Only one character per time leaves one way to each end. */
	if (once->kind != ZED_RX_CHAR && once->kind != ZED_RX_ANY && once->kind != ZED_RX_SET)
		return 0;

	/* The copies after it have to be of the same kind. */
	if (rest != NULL && (rest->flags & ZED_RX_NODE_LINEAR) == 0)
		return 0;

	/* Its only choices are how often the one character is taken. */
	return 1;
}

/*
 * Puts each run of two or more children that are CHAR, ANY, SET or ASSERT
 * leaves under one new CAT, which takes the place of the run.  Each of these
 * matches one length only.  A node that can match more than one length stays
 * where it is: joined, two of them would be the longest together rather than
 * each the longest in turn from the left.
 *
 * On failure the children of the node are the same nodes as before, in the
 * same order, though some runs are already joined.
 */
static int
bundle_children(struct zed_rx_tree *tree, struct zed_rx_node *node)
{
	struct zed_rx_node *joined;
	size_t read;
	size_t write;
	size_t end;
	size_t k;
	int status;

	/* Walks the children; write is where the next child of the new list goes, and is never beyond read. */
	read = 0;
	write = 0;
	while (read < node->child_count) {
		/* A child that is not such a leaf stays where it is. */
		if ((JOINED_KINDS & (1U << node->child[read]->kind)) == 0) {
			node->child[write] = node->child[read];
			write++;
			read++;
			continue;
		}

		/* Finds where the run of leaves ends. */
		end = read;
		while (end < node->child_count &&
		       (JOINED_KINDS & (1U << node->child[end]->kind)) != 0)
			end++;

		/* A run of one child stays as it is. */
		if (end - read < 2) {
			node->child[write] = node->child[read];
			write++;
			read = end;
			continue;
		}

		/* Makes the CAT that holds the run; leaves hold no group, back reference or minimal repetition. */
		joined = __zed_rx_node_new(tree, ZED_RX_CAT);
		if (joined == NULL)
			goto failed;

		for (k = read;
		     k < end;
		     k++) {
			status = __zed_rx_node_add_child(joined, node->child[k]);
			if (status != REG_OK)
				goto failed;
		}

		/* The CAT takes the place of the run; it holds only leaves, so its ends need no choice. */
		joined->flags |= ZED_RX_NODE_LINEAR;
		node->child[write] = joined;
		write++;
		read = end;
	}

	node->child_count = write;

	/* Succeeded: no run of two or more leaves is left. */
	return REG_OK;

failed:
	/* Moves the children not looked at yet up behind the ones kept, so the list stays whole. */
	while (read < node->child_count) {
		node->child[write] = node->child[read];
		write++;
		read++;
	}
	node->child_count = write;

	/* Reports that a new node could not be made. */
	return REG_ESPACE;
}

/*
 * Makes the chain of the optional copies copy[min] .. copy[max - 1] of a
 * repetition (min < max), nested so that a later copy is taken only after the
 * earlier one: an OPT around a CAT of copy[min] and the next OPT, and so on,
 * with the last copy alone in the innermost OPT.  The chain is made from the
 * outside in, so nodes are made before their children are put in them.
 * Returns the outermost OPT, or NULL when memory runs out.
 *
 * Every OPT of a minimal repetition is marked MINIMAL.  An OPT that a copy of
 * the body comes before is marked TAIL: the repetition has taken part by then,
 * so the rule on empty times of a repetition gives no reason to take an empty
 * one there.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.6 and XBD 9.4.6.
 */
static struct zed_rx_node *
optional_chain(struct zed_rx_tree *tree, struct zed_rx_node **copy, int min,
		int max, int minimal)
{
	struct zed_rx_node *outer;
	struct zed_rx_node *current;
	struct zed_rx_node *cat;
	struct zed_rx_node *next;
	int status;
	int i;

	/* Makes the outermost optional copy; the loop fills it and each one it makes inside it. */
	outer = __zed_rx_node_new(tree, ZED_RX_OPT);
	if (outer == NULL)
		return NULL;

	/* A repetition that prefers fewer is marked. */
	if (minimal)
		outer->flags |= ZED_RX_NODE_MINIMAL;

	/* Only the OPT around the first copy of the body has no copy before it. */
	if (min > 0)
		outer->flags |= ZED_RX_NODE_TAIL;

	/* Puts each copy but the last in front of the next optional one. */
	current = outer;
	for (i = min;
	     i < max - 1;
	     i++) {
		cat = __zed_rx_node_new(tree, ZED_RX_CAT);
		if (cat == NULL)
			return NULL;

		status = __zed_rx_node_add_child(current, cat);
		if (status != REG_OK)
			return NULL;

		status = __zed_rx_node_add_child(cat, copy[i]);
		if (status != REG_OK)
			return NULL;

		next = __zed_rx_node_new(tree, ZED_RX_OPT);
		if (next == NULL)
			return NULL;

		status = __zed_rx_node_add_child(cat, next);
		if (status != REG_OK)
			return NULL;

		/* A copy of the body comes before every inner OPT. */
		next->flags |= ZED_RX_NODE_TAIL;
		if (minimal)
			next->flags |= ZED_RX_NODE_MINIMAL;

		current = next;
	}

	/* The innermost OPT holds the last copy alone. */
	status = __zed_rx_node_add_child(current, copy[max - 1]);
	if (status != REG_OK)
		return NULL;

	/* Succeeded: the outermost optional copy. */
	return outer;
}
