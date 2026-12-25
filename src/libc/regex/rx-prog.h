/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The programs (nondeterministic automata) made from the tree.
 */

#ifndef SRC_LIBC_REGEX_RX_PROG_H
#define SRC_LIBC_REGEX_RX_PROG_H

#include "src/libc/regex/rx-tree.h"

#include <stdint.h>

enum zed_rx_op {
	ZED_RX_OP_CHAR,      /* one character equal to arg (icase: as __zed_rx_same) */
	ZED_RX_OP_ANY,       /* one character not above ZED_RX_CHAR_MAX (arg 1: not a newline) */
	ZED_RX_OP_ANY_ALL,   /* one character of any code */
	ZED_RX_OP_SET,       /* one character in set number arg */
	ZED_RX_OP_ASSERT,    /* no character; the zed_rx_assert arg holds here */
	ZED_RX_OP_SPLIT,     /* no character; go to next and to other */
	ZED_RX_OP_JUMP,      /* no character; go to next */
	ZED_RX_OP_MATCH      /* the end */
};

/*
 * What a JUMP of the forward program marks, for the table of rx-walk.h; the
 * meaning of the program is not changed by it.
 */
enum zed_rx_mark {
	ZED_RX_MARK_NONE,
	ZED_RX_MARK_OPEN,     /* group arg begins */
	ZED_RX_MARK_CLOSE,    /* group arg ends */
	ZED_RX_MARK_UNSET     /* a repetition begins: groups arg .. other - 1 are cleared */
};

struct zed_rx_inst {
	/* zed_rx_op */
	unsigned char op;

	/* CHAR: 1 to compare ignoring case. */
	unsigned char icase;

	/* JUMP of the forward program: zed_rx_mark, what it does to the groups. */
	unsigned char mark;

	/* CHAR: code; ANY: 1 for no newline; SET: set number; ASSERT: zed_rx_assert. */
	uint32_t arg;

	/* The next instruction, an index into the pool (not for MATCH). */
	uint32_t next;

	/*
	 * SPLIT: the other next instruction.  A character instruction of the
	 * forward program: its place number, which the table of rx-scan.h gives.
	 */
	uint32_t other;
};

/* One program: instructions first .. first + count - 1 of the pool, entered at start. */
struct zed_rx_program {
	size_t first;
	size_t count;
	size_t start;

	/* 1: made backward (the children of a CAT in the opposite order). */
	int backward;
};

struct zed_rx_pool {
	/* Every instruction, owned. */
	struct zed_rx_inst *inst;
	size_t count;
	size_t room;

	/* Every program, owned. */
	struct zed_rx_program *program;
	size_t program_count;
	size_t program_room;
};

/* Makes an empty pool. */
void __zed_rx_pool_init(struct zed_rx_pool *pool);

/* The program numbers __zed_rx_plan makes. */
#define ZED_RX_FORWARD 0U
#define ZED_RX_BACKWARD 1U

/*
 * Appends the program of the whole tree, forward or backward (the children of
 * a CAT in the opposite order), with relaxed every BACKREF as any string
 * (ANY_ALL repeated); a BACKREF without relaxed is a caller error.  Every
 * node's part ends in a JUMP, and the node's entry and exit for this direction
 * are stored in the node.  The program accepts exactly the
 * strings the root matches (reversed when backward), with the assertions in
 * place; from a node's entry to its exit it accepts exactly what the node
 * matches.  Stores the program's number.  Returns REG_OK, or REG_ESPACE when
 * memory runs out or the pool would pass ZED_RX_PROGRAM_MAX instructions
 * (nothing is appended).
 */
int __zed_rx_compile(struct zed_rx_pool *pool, struct zed_rx_tree *tree, int backward, int relaxed, size_t *number);

/*
 * Makes the forward program (number ZED_RX_FORWARD) and the backward program
 * (ZED_RX_BACKWARD) of a finished tree, relaxed when the tree has back
 * references.  The pool must be empty.  Returns REG_OK or REG_ESPACE.
 */
int __zed_rx_plan(struct zed_rx_pool *pool, struct zed_rx_tree *tree);

/* Frees every instruction and program; the pool is then empty. */
void __zed_rx_pool_free(struct zed_rx_pool *pool);

#endif
