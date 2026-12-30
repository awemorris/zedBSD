/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The trees that bc's lines are parsed into and run from.
 */

#ifndef KERN_BC_PROGRAM_H
#define KERN_BC_PROGRAM_H

/* What a node does. */
enum bc_node_kind {
	BC_NUMBER,		/* a constant, its digits in text */
	BC_VARIABLE,		/* a variable, its name in text */
	BC_SCALE,		/* the variables with a meaning of their own */
	BC_IBASE,
	BC_OBASE,
	BC_NEGATE,
	BC_ADD,
	BC_SUBTRACT,
	BC_MULTIPLY,
	BC_DIVIDE,
	BC_REMAINDER,
	BC_POWER,
	BC_LESS,
	BC_LESS_EQUAL,
	BC_GREATER,
	BC_GREATER_EQUAL,
	BC_EQUAL,
	BC_NOT_EQUAL,
	BC_ASSIGN,		/* operation is the one of op=, or BC_ASSIGN */
	BC_PRE_ADJUST,		/* ++x and --x: operation is BC_ADD or BC_SUBTRACT */
	BC_POST_ADJUST,		/* x++ and x-- */
	BC_LENGTH,
	BC_SCALE_OF,
	BC_SQRT,
	BC_PRINT,		/* a statement whose value is written */
	BC_DISCARD,		/* a statement whose value is not */
	BC_QUIT
};

/* One node of a statement.  The tree owns its children and its text. */
struct bc_node {
	enum bc_node_kind kind;
	enum bc_node_kind operation;	/* The operation of += and of ++, or BC_ASSIGN. */
	char *text;			/* The digits of a number or the name of a variable. */
	struct bc_node *left;
	struct bc_node *right;
	struct bc_node *next;		/* The next statement of the same line. */
	unsigned line;
};

#endif
