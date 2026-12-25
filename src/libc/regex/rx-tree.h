/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree a pattern is parsed into, and the expansion of repetitions.
 */

#ifndef SRC_LIBC_REGEX_RX_TREE_H
#define SRC_LIBC_REGEX_RX_TREE_H

#include "src/libc/regex/rx-set.h"

enum zed_rx_kind {
	ZED_RX_EMPTY,     /* the empty string */
	ZED_RX_CHAR,      /* code */
	ZED_RX_ANY,       /* any character (ZED_RX_NODE_NO_NEWLINE: not a newline) */
	ZED_RX_SET,       /* the set number value */
	ZED_RX_ASSERT,    /* the zed_rx_assert in value */
	ZED_RX_BACKREF,   /* the string group value matched */
	ZED_RX_GROUP,     /* group value (1 ..) around child[0] */
	ZED_RX_CAT,       /* child[0] .. child[n - 1] one after another; n >= 2 */
	ZED_RX_ALT,       /* one of child[0] .. child[n - 1]; n >= 2 */
	ZED_RX_OPT,       /* child[0] or nothing */
	ZED_RX_STAR       /* child[0] any number of times */
};

enum zed_rx_assert {
	ZED_RX_AT_WORD_EDGE = 1,    /* \b */
	ZED_RX_AT_NOT_WORD_EDGE,    /* \B */
	ZED_RX_AT_WORD_START,       /* \< */
	ZED_RX_AT_WORD_END,         /* \> */
	ZED_RX_AT_LINE_START,       /* ^ */
	ZED_RX_AT_LINE_END          /* $ */
};

/*
 * A minimal repetition: of the ends the rest of the expression allows, this
 * node takes the shortest.  An OPT or STAR so marked also stops as soon as it
 * may, and takes no empty time.
 */
#define ZED_RX_NODE_MINIMAL 0x01U

/* One time of a repetition: the groups in it are cleared when it takes part. */
#define ZED_RX_NODE_ITERATION 0x02U

/* ANY, CHAR: case and newline handling (set by the parser from cflags). */
#define ZED_RX_NODE_NO_NEWLINE 0x04U
#define ZED_RX_NODE_ICASE 0x08U

/* Set by __zed_rx_tree_finish: what the node holds (itself included). */
#define ZED_RX_NODE_HAS_GROUP 0x10U
#define ZED_RX_NODE_HAS_BACKREF 0x20U
#define ZED_RX_NODE_HAS_MINIMAL 0x40U

/* Set by __zed_rx_tree_finish: any of the three above; the resolver splits this node. */
#define ZED_RX_NODE_RESOLVE 0x80U

/*
 * OPT, STAR: at least one time of the same repetition has taken part before
 * this node, so it does not add an empty one.
 */
#define ZED_RX_NODE_TAIL 0x100U

/*
 * Set by __zed_rx_tree_finish: the node holds a BACKREF, or a GROUP that some
 * BACKREF names (itself included).
 */
#define ZED_RX_NODE_LIVE 0x200U

/*
 * The only choices in the node are minimal repetitions of one character
 * (CHAR, ANY or SET), so that the end the rules prefer is always the lowest
 * one that lets the rest go on.  Set by __zed_rx_tree_finish.
 */
#define ZED_RX_NODE_LINEAR 0x400U

/* No program. */
#define ZED_RX_NO_PROGRAM ((size_t)-1)

struct zed_rx_node {
	enum zed_rx_kind kind;

	/* ZED_RX_NODE_* */
	unsigned flags;

	/* CHAR: the character. */
	zed_rx_code code;

	/* SET: set number; ASSERT: zed_rx_assert; GROUP, BACKREF: group number. */
	size_t value;

	/* The children (owned by the tree, as every node); NULL when none. */
	struct zed_rx_node **child;
	size_t child_count;
	size_t child_room;

	/* Set by __zed_rx_tree_finish: the groups in this node are group_low .. group_high - 1 (none when equal). */
	size_t group_low;
	size_t group_high;

	/*
	 * Set by __zed_rx_plan: the first instruction of this node's part of the
	 * forward and the backward program, and the JUMP that ends it (indexes
	 * into the pool), or ZED_RX_NO_PROGRAM.
	 */
	size_t forward_entry;
	size_t forward_exit;
	size_t backward_entry;
	size_t backward_exit;

	/* The position in the tree's list of nodes. */
	size_t index;
};

struct zed_rx_tree {
	/* Every node made, owned. */
	struct zed_rx_node **node;
	size_t node_count;
	size_t node_room;

	/* The sets SET nodes name, owned. */
	struct zed_rx_set *set;
	size_t set_count;
	size_t set_room;

	/* The whole expression; NULL until the parse ends. */
	struct zed_rx_node *root;

	/* How many groups (re_nsub). */
	size_t group_count;

	/* The cflags of regcomp. */
	int cflags;

	/* Set by __zed_rx_tree_finish from the root's flags. */
	int has_backref;
	int has_minimal;

	/* Set by __zed_rx_tree_finish: bit g is 1 when a BACKREF names group g (1 .. 9). */
	unsigned referenced;
};

/* Makes an empty tree. */
void __zed_rx_tree_init(struct zed_rx_tree *tree, int cflags);

/*
 * Makes a node of a kind with no children, flags 0, programs none, and puts it
 * in the tree's list.  Returns NULL when memory runs out or the tree already
 * has ZED_RX_NODES_MAX nodes.
 */
struct zed_rx_node *__zed_rx_node_new(struct zed_rx_tree *tree, enum zed_rx_kind kind);

/* Appends a child.  Returns REG_OK or REG_ESPACE. */
int __zed_rx_node_add_child(struct zed_rx_node *parent, struct zed_rx_node *child);

/*
 * Moves a finished set into the tree (set is then empty) and stores its
 * number.  Returns REG_OK or REG_ESPACE (set is then freed).
 */
int __zed_rx_tree_add_set(struct zed_rx_tree *tree, struct zed_rx_set *set, size_t *number);

/*
 * Copies a node and everything under it (sets are shared by number, group
 * numbers kept).  Returns NULL when memory runs out or the node limit is
 * reached (the nodes made so far stay in the tree's list and are freed with it).
 */
struct zed_rx_node *__zed_rx_node_copy(struct zed_rx_tree *tree, const struct zed_rx_node *node);

/*
 * The repetition body{min,max} (max -1: no limit; 0 <= min <= 255, max -1 or
 * min <= max <= 255), expanded: min copies one after another,
 * then max - min nested OPTs, or one STAR.  Each copy is marked ITERATION.  An
 * OPT holds the last copy itself, or a CAT (not marked ITERATION) of one copy
 * and the next OPT.  An OPT or STAR that a copy of the body comes before is
 * marked TAIL.  With minimal, the node returned and each OPT and STAR made here
 * are marked MINIMAL; only when min equals max and the body is an EMPTY, CHAR,
 * ANY, SET, ASSERT or BACKREF, which can end at one place only, is the node
 * returned left as it is.  body is used as the first copy.  max 0 gives an
 * EMPTY node.  Returns the node, or NULL (REG_ESPACE).
 */
struct zed_rx_node *__zed_rx_repeat(struct zed_rx_tree *tree, struct zed_rx_node *body, int min, int max, int minimal);

/*
 * Sets the HAS_*, RESOLVE, LIVE, group_low and group_high of every node under
 * the root, and has_backref, has_minimal and referenced of the tree; then, in
 * every RESOLVE CAT, puts each run of two or more children that are a CHAR, ANY,
 * SET or ASSERT under one new CAT child.  Returns REG_OK, or REG_ESPACE when a new
 * node cannot be made (the tree still owns everything).
 */
int __zed_rx_tree_finish(struct zed_rx_tree *tree);

/* Frees every node and set; the tree is then empty. */
void __zed_rx_tree_free(struct zed_rx_tree *tree);

#endif
