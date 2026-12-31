/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The syntax tree of WGSL, the shading language of WebGPU.
 *
 * A module holds a copy of its source, the tokens of token.h and an array of
 * nodes.  A node is named by its number in that array, and 0 names no node.
 * A list is named by the number of its first node, and each node of it gives
 * the next in `next`.  The tree is made once and never changes, so any thread
 * may use it; what a later stage finds out about a node goes in an array of
 * its own, indexed by the same number.
 *
 * What is below a node, by its kind (a column left empty is 0, and 0 means
 * there is none; `token` is the token that says what the node is):
 *
 *   kind               token     a                   b                   c                   d
 *   MODULE             0         directives          declarations, with
 *                                                    CONST_ASSERT, in order
 *   ENABLE REQUIRES    the word  WORD list
 *   DIAGNOSTIC         the word  WORD (severity)     WORD (rule)
 *   WORD (names nothing) name    WORD after a '.'
 *   ATTRIBUTE          name      arguments (expressions or WORDs); detail = enum wgsl_attribute
 *   ALIAS              name      type
 *   CONST OVERRIDE     name      VAR's template      type                value
 *   LET VAR                      arguments
 *   CONST_ASSERT       the word  expression
 *   STRUCT             name      MEMBER list
 *   MEMBER PARAMETER   name      type
 *   FUNCTION           name      PARAMETER list      RESULT              BLOCK
 *   RESULT             type name type
 *   BLOCK              '{'       statements
 *   IF                 'if'      BRANCH list (at least one)
 *   BRANCH             'if' or   condition           BLOCK
 *                      'else'    (0 for else)
 *   SWITCH             'switch'  expression          BLOCK of CASEs only
 *   CASE               'case' or selectors           BLOCK
 *                      'default' (expressions or DEFAULT)
 *   DEFAULT (as a      'default'
 *   selector)
 *   LOOP               'loop'    BLOCK without       the continuing BLOCK
 *                                continuing
 *   FOR                'for'     initializer         condition           update              BLOCK
 *   WHILE              'while'   condition           BLOCK
 *   BREAK CONTINUE     the word
 *   DISCARD
 *   BREAK_IF           'break'   condition
 *   RETURN             'return'  value
 *   ASSIGN             operator  left (0 for _)      right; detail = ASSIGN or a compound token kind
 *   STEP               operator  left; detail = PLUS_PLUS or MINUS_MINUS
 *   CALL_STATEMENT     callee    CALL
 *   LITERAL            literal   (the value is in the token)
 *   NAME               name      template arguments (0 when there are none)
 *   CALL               callee    NAME                arguments
 *   INDEX              '['       base                index
 *   ACCESS             name      base
 *                      after '.'
 *   UNARY              operator  operand; detail = MINUS BANG TILDE STAR or AND
 *   BINARY             operator  left                right; detail = the operator's token kind
 *
 * Parentheses make no node; the node inside them covers them.  The two signs
 * a "--" or "&&" is split into share that one token, and their detail is
 * MINUS or AND.  An empty statement or declaration (';') makes no node, and a
 * declaration or a statement does not cover the ';' that ends it.  MODULE
 * covers every token up to the END and is the last node of the array.  Each
 * other node has one parent, or one place in a list.
 */

#ifndef KEILAND_BROWSER_WGSL_TREE_H
#define KEILAND_BROWSER_WGSL_TREE_H

#include <stddef.h>
#include <stdint.h>

#include "wgsl/token.h"

/* The bounds a tree is kept in, whatever the source. */
#define WGSL_MAX_NODES		(512U * 1024U)
#define WGSL_MAX_NESTING	128U
#define WGSL_MAX_HEIGHT		512U
#define WGSL_MAX_BLOCKS		127U
#define WGSL_MAX_MEMBERS	1023U
#define WGSL_MAX_PARAMETERS	255U
#define WGSL_MAX_SELECTORS	1023U

/* The kinds of node; the expressions are the last ones, from LITERAL. */
enum wgsl_node_kind {
	WGSL_NODE_NONE,
	/* The module and its directives. */
	WGSL_NODE_MODULE, WGSL_NODE_ENABLE, WGSL_NODE_REQUIRES, WGSL_NODE_DIAGNOSTIC, WGSL_NODE_WORD, WGSL_NODE_ATTRIBUTE,
	/* The declarations. */
	WGSL_NODE_ALIAS, WGSL_NODE_CONST, WGSL_NODE_OVERRIDE, WGSL_NODE_LET, WGSL_NODE_VAR, WGSL_NODE_CONST_ASSERT,
	WGSL_NODE_STRUCT, WGSL_NODE_MEMBER, WGSL_NODE_FUNCTION, WGSL_NODE_PARAMETER, WGSL_NODE_RESULT,
	/* The statements. */
	WGSL_NODE_BLOCK, WGSL_NODE_IF, WGSL_NODE_BRANCH, WGSL_NODE_SWITCH, WGSL_NODE_CASE, WGSL_NODE_DEFAULT,
	WGSL_NODE_LOOP, WGSL_NODE_FOR, WGSL_NODE_WHILE, WGSL_NODE_BREAK, WGSL_NODE_BREAK_IF, WGSL_NODE_CONTINUE,
	WGSL_NODE_RETURN, WGSL_NODE_DISCARD, WGSL_NODE_ASSIGN, WGSL_NODE_STEP, WGSL_NODE_CALL_STATEMENT,
	/* The expressions; a type is one of them (a NAME). */
	WGSL_NODE_LITERAL, WGSL_NODE_NAME, WGSL_NODE_CALL, WGSL_NODE_INDEX, WGSL_NODE_ACCESS, WGSL_NODE_UNARY, WGSL_NODE_BINARY,
	WGSL_NODE_COUNT
};

/* The attributes, in the order of their names. */
enum wgsl_attribute {
	WGSL_ATTRIBUTE_ALIGN, WGSL_ATTRIBUTE_BINDING, WGSL_ATTRIBUTE_BLEND_SRC, WGSL_ATTRIBUTE_BUILTIN,
	WGSL_ATTRIBUTE_COMPUTE, WGSL_ATTRIBUTE_CONST, WGSL_ATTRIBUTE_DIAGNOSTIC, WGSL_ATTRIBUTE_FRAGMENT,
	WGSL_ATTRIBUTE_GROUP, WGSL_ATTRIBUTE_ID, WGSL_ATTRIBUTE_INTERPOLATE, WGSL_ATTRIBUTE_INVARIANT,
	WGSL_ATTRIBUTE_LOCATION, WGSL_ATTRIBUTE_MUST_USE, WGSL_ATTRIBUTE_SIZE, WGSL_ATTRIBUTE_SUBGROUP_SIZE,
	WGSL_ATTRIBUTE_VERTEX, WGSL_ATTRIBUTE_WORKGROUP_SIZE,
	WGSL_ATTRIBUTE_COUNT
};

/*
 * One node of a syntax tree.  Nodes are named by their number in the module's
 * array; 0 names no node.  A node's number is greater than those of
 * everything below it, so going through the array upwards meets every operand
 * before the expression that uses it.
 */
struct wgsl_node {
	uint16_t kind;		/* enum wgsl_node_kind */
	uint16_t detail;	/* an operator's token kind, or an enum wgsl_attribute */
	uint32_t height;	/* 1 above the highest node below it */
	uint32_t token;		/* the token that says what it is: a name, an operator */
	uint32_t first;		/* the first and the last token it covers */
	uint32_t last;
	uint32_t next;		/* the next node of the list it is in */
	uint32_t attributes;	/* the first of its attributes */
	uint32_t a, b, c, d;	/* what is below it, by its kind */
};

/* A shader's source, its tokens and its tree.  It never changes once read, so any thread may use it. */
struct wgsl_module {
	char *source;
	size_t length;
	struct wgsl_token *tokens;
	uint32_t token_count;
	struct wgsl_node *nodes;
	uint32_t node_count;
	uint32_t root;
};

/* Reading a source into its tree and what a later stage asks of it (tree.c). */
int wgsl_module_read(const char *source, size_t length, struct wgsl_module **module, struct wgsl_error *error);
void wgsl_module_free(struct wgsl_module *module);
const char *wgsl_module_text(const struct wgsl_module *module, uint32_t token, size_t *length);
void wgsl_module_error(const struct wgsl_module *module, uint32_t node, const char *text, struct wgsl_error *error);

#endif
