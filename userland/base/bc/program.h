/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The trees that bc's lines are parsed into and run from, and the functions
 * a program defines.
 */

#ifndef KERN_BC_PROGRAM_H
#define KERN_BC_PROGRAM_H

#include <stddef.h>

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
	BC_BLOCK,		/* the statements of body in braces */
	BC_IF,			/* left the condition, body, extra the else */
	BC_WHILE,		/* left the condition, body */
	BC_FOR,			/* left, right and extra the parts in (), body */
	BC_BREAK,
	BC_CONTINUE,
	BC_RETURN,		/* left the value, NULL for none */
	BC_STRING,		/* a string written as it is, in text */
	BC_ELEMENT,		/* an element of the array text, left the index */
	BC_ARRAY,		/* the whole array text, as an argument */
	BC_CALL,		/* the function text, left the arguments by next */
	BC_DEFINE		/* function, which the run takes */
};


/* One node of a statement.  The tree owns its children and its text. */
struct bc_node {
	enum bc_node_kind kind;
	enum bc_node_kind operation;	/* The operation of += and of ++, or BC_ASSIGN. */
	char *text;			/* The digits of a number or the name of a variable. */
	struct bc_node *left;
	struct bc_node *right;
	struct bc_node *extra;
	struct bc_node *body;		/* The statement or statements inside. */
	struct bc_node *next;		/* The next statement of the list. */
	struct bc_function *function;
	unsigned line;
};

/* A parameter or an auto of a function: a variable, or a whole array. */
struct bc_name {
	char *name;
	int array;
};

/* A function a program defines.  It owns its names and its body. */
struct bc_function {
	char *name;
	struct bc_name *local;		/* The parameters, then the autos. */
	size_t parameter_count;
	size_t local_count;
	struct bc_node *body;
	int library;			/* of bc -l: its numbers are base 10 */
	struct bc_function *next;
};

#endif
