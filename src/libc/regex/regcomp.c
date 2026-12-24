/*
  regcomp.c - TRE POSIX compatible regex compilation functions.

  Copyright (c) 2001-2009 Ville Laurikari <vl@iki.fi>
  All rights reserved.

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions
  are met:

    1. Redistributions of source code must retain the above copyright
       notice, this list of conditions and the following disclaimer.

    2. Redistributions in binary form must reproduce the above copyright
       notice, this list of conditions and the following disclaimer in the
       documentation and/or other materials provided with the distribution.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDER AND CONTRIBUTORS
  ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
  A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT
  HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
  SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
  LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
  DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
  THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
  (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
  OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

*/

#include <string.h>
#include <stdlib.h>
#include <regex.h>
#include <limits.h>
#include <stdint.h>
#include <ctype.h>

#include "tre.h"
#include "src/libc/locale-collate.h"

#include <assert.h>

/***********************************************************************
 from tre-compile.h
***********************************************************************/

typedef struct {
	int position;
	int code_min;
	int code_max;
	int *tags;
	int assertions;
	tre_ctype_t class;
	tre_ctype_t *neg_classes;
	int backref;
} tre_pos_and_tags_t;

/*
 * The most positions and transitions together that a compiled expression can
 * have.  One more still fits in an int.  A test sets a smaller number.
 */
#ifndef COUNT_MAX
#define COUNT_MAX (INT_MAX - 1)
#endif

/***********************************************************************
 from tre-ast.c and tre-ast.h
***********************************************************************/

/* The different AST node types. */
typedef enum { LITERAL, CATENATION, ITERATION, UNION } tre_ast_type_t;

/* Special subtypes of TRE_LITERAL. */
#define EMPTY -1     /* Empty leaf (denotes empty string). */
#define ASSERTION -2 /* Assertion leaf. */
#define TAG -3	     /* Tag leaf. */
#define BACKREF -4   /* Back reference leaf. */

#define IS_SPECIAL(x) ((x)->code_min < 0)
#define IS_EMPTY(x) ((x)->code_min == EMPTY)
#define IS_ASSERTION(x) ((x)->code_min == ASSERTION)
#define IS_TAG(x) ((x)->code_min == TAG)
#define IS_BACKREF(x) ((x)->code_min == BACKREF)

/*
 * One way a node matches the empty string: the assertions that must hold where
 * it does, and the tags it sets, in order, ending with -1.
 */
typedef struct {
	int assertions;
	int *tags;
} tre_empty_path_t;

/*
 * The most paths a list can hold: a path that asks for all that an earlier one
 * asks for is left out, so each of the sets of the six assertions is in it once
 * at most.
 */
#define TRE_EMPTY_PATHS_MAX 64

/* A generic AST node.  All AST nodes consist of this node on the top
   level with `obj' pointing to the actual content. */
typedef struct {
	tre_ast_type_t type; /* Type of the node. */
	void *obj;	     /* Pointer to actual node. */
	int nullable;
	int submatch_id;
	int num_submatches;
	int num_tags;
	tre_pos_and_tags_t *firstpos;
	tre_pos_and_tags_t *lastpos;

	/* The empty paths of a nullable node, in the order they are preferred. */
	tre_empty_path_t *empty_paths;
	int num_empty_paths;
} tre_ast_node_t;

/* A "literal" node.  These are created for assertions, back references,
   tags, matching parameter settings, and all expressions that match one
   character. */
typedef struct {
	long code_min;
	long code_max;
	int position;
	tre_ctype_t class;
	tre_ctype_t *neg_classes;
} tre_literal_t;

/* A "catenation" node.	 These are created when two regexps are concatenated.
   If there are more than one subexpressions in sequence, the `left' part
   holds all but the last, and `right' part holds the last subexpression
   (catenation is left associative). */
typedef struct {
	tre_ast_node_t *left;
	tre_ast_node_t *right;
} tre_catenation_t;

/* An "iteration" node.	 These are created for the "*", "+", "?", and "{m,n}"
   operators. */
typedef struct {
	/* Subexpression to match. */
	tre_ast_node_t *arg;
	/* Minimum number of consecutive matches. */
	int min;
	/* Maximum number of consecutive matches. */
	int max;
	/* If 0, match as many characters as possible, if 1 match as few as
	   possible.	Note that this does not always mean the same thing as
	   matching as many/few repetitions as possible. */
	unsigned int minimal : 1;
} tre_iteration_t;

/* An "union" node.  These are created for the "|" operator. */
typedef struct {
	tre_ast_node_t *left;
	tre_ast_node_t *right;
} tre_union_t;

static tre_ast_node_t *
tre_ast_new_node(tre_mem_t mem, int type, void *obj)
{
	tre_ast_node_t *node = tre_mem_calloc(mem, sizeof *node);
	if (!node || !obj)
		return 0;
	node->obj = obj;
	node->type = type;
	node->nullable = -1;
	node->submatch_id = -1;
	return node;
}

static tre_ast_node_t *
tre_ast_new_literal(tre_mem_t mem, int code_min, int code_max, int position)
{
	tre_ast_node_t *node;
	tre_literal_t *lit;

	lit = tre_mem_calloc(mem, sizeof *lit);
	node = tre_ast_new_node(mem, LITERAL, lit);
	if (!node)
		return 0;
	lit->code_min = code_min;
	lit->code_max = code_max;
	lit->position = position;
	return node;
}

static tre_ast_node_t *
tre_ast_new_iter(tre_mem_t mem, tre_ast_node_t *arg, int min, int max,
		 int minimal)
{
	tre_ast_node_t *node;
	tre_iteration_t *iter;

	iter = tre_mem_calloc(mem, sizeof *iter);
	node = tre_ast_new_node(mem, ITERATION, iter);
	if (!node)
		return 0;
	iter->arg = arg;
	iter->min = min;
	iter->max = max;
	iter->minimal = minimal;
	node->num_submatches = arg->num_submatches;
	return node;
}

static tre_ast_node_t *
tre_ast_new_union(tre_mem_t mem, tre_ast_node_t *left, tre_ast_node_t *right)
{
	tre_ast_node_t *node;
	tre_union_t *un;

	if (!left)
		return right;
	un = tre_mem_calloc(mem, sizeof *un);
	node = tre_ast_new_node(mem, UNION, un);
	if (!node || !right)
		return 0;
	un->left = left;
	un->right = right;
	node->num_submatches = left->num_submatches + right->num_submatches;
	return node;
}

static tre_ast_node_t *
tre_ast_new_catenation(tre_mem_t mem, tre_ast_node_t *left,
		       tre_ast_node_t *right)
{
	tre_ast_node_t *node;
	tre_catenation_t *cat;

	if (!left)
		return right;
	cat = tre_mem_calloc(mem, sizeof *cat);
	node = tre_ast_new_node(mem, CATENATION, cat);
	if (!node)
		return 0;
	cat->left = left;
	cat->right = right;
	node->num_submatches = left->num_submatches + right->num_submatches;
	return node;
}

/***********************************************************************
 from tre-stack.c and tre-stack.h
***********************************************************************/

typedef struct tre_stack_rec tre_stack_t;

/* Creates a new stack object.	`size' is initial size in bytes, `max_size'
   is maximum size, and `increment' specifies how much more space will be
   allocated with realloc() if all space gets used up.	Returns the stack
   object or NULL if out of memory. */
static tre_stack_t *tre_stack_new(int size, int max_size, int increment);

/* The empty paths of nodes and the sets of positions they make, for tre_compute_nfl(). */
static void tre_add_empty_path(tre_empty_path_t *paths, int *count, int assertions, int *tags);
static int tre_empty_path_covered(const tre_empty_path_t *paths, int count, int assertions);
static reg_errcode_t tre_build_empty_paths(tre_mem_t mem, const tre_tnfa_t *tnfa, tre_ast_node_t *node);
static int tre_position_covered(const tre_pos_and_tags_t *set, int count, int position, int assertions);

/* Frees the stack object. */
static void tre_stack_destroy(tre_stack_t *s);

/* Returns the current number of objects in the stack. */
static int tre_stack_num_objects(tre_stack_t *s);

/* Each tre_stack_push_*(tre_stack_t *s, <type> value) function pushes
   `value' on top of stack `s'.  Returns REG_ESPACE if out of memory.
   This tries to realloc() more space before failing if maximum size
   has not yet been reached.  Returns REG_OK if successful. */
#define declare_pushf(typetag, type)                                           \
	static reg_errcode_t tre_stack_push_##typetag(tre_stack_t *s,          \
						      type value)

declare_pushf(voidptr, void *);
declare_pushf(int, int);

/* Each tre_stack_pop_*(tre_stack_t *s) function pops the topmost
   element off of stack `s' and returns it.  The stack must not be
   empty. */
#define declare_popf(typetag, type)                                            \
	static type tre_stack_pop_##typetag(tre_stack_t *s)

declare_popf(voidptr, void *);
declare_popf(int, int);

/* Just to save some typing. */
#define STACK_PUSH(s, typetag, value)                                          \
	do {                                                                   \
		status = tre_stack_push_##typetag(s, value);                   \
	} while (/*CONSTCOND*/ 0)

#define STACK_PUSHX(s, typetag, value)                                         \
	{                                                                      \
		status = tre_stack_push_##typetag(s, value);                   \
		if (status != REG_OK)                                          \
			break;                                                 \
	}

#define STACK_PUSHR(s, typetag, value)                                         \
	{                                                                      \
		reg_errcode_t _status;                                         \
		_status = tre_stack_push_##typetag(s, value);                  \
		if (_status != REG_OK)                                         \
			return _status;                                        \
	}

union tre_stack_item {
	void *voidptr_value;
	int int_value;
};

struct tre_stack_rec {
	int size;
	int max_size;
	int increment;
	int ptr;
	union tre_stack_item *stack;
};

static tre_stack_t *
tre_stack_new(int size, int max_size, int increment)
{
	tre_stack_t *s;

	s = xmalloc(sizeof(*s));
	if (s != NULL) {
		s->stack = xmalloc(sizeof(*s->stack) * size);
		if (s->stack == NULL) {
			xfree(s);
			return NULL;
		}
		s->size = size;
		s->max_size = max_size;
		s->increment = increment;
		s->ptr = 0;
	}
	return s;
}

static void
tre_stack_destroy(tre_stack_t *s)
{
	xfree(s->stack);
	xfree(s);
}

static int
tre_stack_num_objects(tre_stack_t *s)
{
	return s->ptr;
}

static reg_errcode_t
tre_stack_push(tre_stack_t *s, union tre_stack_item value)
{
	if (s->ptr < s->size) {
		s->stack[s->ptr] = value;
		s->ptr++;
	} else {
		if (s->size >= s->max_size) {
			return REG_ESPACE;
		} else {
			union tre_stack_item *new_buffer;
			int new_size;
			new_size = s->size + s->increment;
			if (new_size > s->max_size)
				new_size = s->max_size;
			new_buffer =
			    xrealloc(s->stack, sizeof(*new_buffer) * new_size);
			if (new_buffer == NULL) {
				return REG_ESPACE;
			}
			assert(new_size > s->size);
			s->size = new_size;
			s->stack = new_buffer;
			tre_stack_push(s, value);
		}
	}
	return REG_OK;
}

#define define_pushf(typetag, type)                                            \
	declare_pushf(typetag, type)                                           \
	{                                                                      \
		union tre_stack_item item;                                     \
		item.typetag##_value = value;                                  \
		return tre_stack_push(s, item);                                \
	}

define_pushf(int, int) define_pushf(voidptr, void *)

#define define_popf(typetag, type)                                             \
	declare_popf(typetag, type)                                            \
	{                                                                      \
		return s->stack[--s->ptr].typetag##_value;                     \
	}

    define_popf(int, int) define_popf(voidptr, void *)

    /***********************************************************************
     from tre-parse.c and tre-parse.h
    ***********************************************************************/

    /* Parse context. */
    typedef struct {
	/* Memory allocator. The AST is allocated using this. */
	tre_mem_t mem;
	/* Stack used for keeping track of regexp syntax. */
	tre_stack_t *stack;
	/* The parsed node after a parse function returns. */
	tre_ast_node_t *n;
	/* Position in the regexp pattern after a parse function returns. */
	const char *s;
	/* The first character of the last subexpression parsed. */
	const char *start;
	/* Current submatch ID. */
	int submatch_id;
	/* Current position (number of literal). */
	int position;
	/* The highest back reference or -1 if none seen so far. */
	int max_backref;
	/* Bit mask of submatch IDs that can be back referenced. */
	int backref_ok;
	/* Compilation flags. */
	int cflags;
} tre_parse_ctx_t;

/* Some macros for expanding \w, \s, etc. */
static const struct {
	char c;
	const char *expansion;
} tre_macros[] = {{'t', "\t"},
		  {'n', "\n"},
		  {'r', "\r"},
		  {'f', "\f"},
		  {'a', "\a"},
		  {'e', "\033"},
		  {'w', "[[:alnum:]_]"},
		  {'W', "[^[:alnum:]_]"},
		  {'s', "[[:space:]]"},
		  {'S', "[^[:space:]]"},
		  {'d', "[[:digit:]]"},
		  {'D', "[^[:digit:]]"},
		  {0, 0}};

/* Expands a macro delimited by `regex' and `regex_end' to `buf', which
   must have at least `len' items.  Sets buf[0] to zero if the there
   is no match in `tre_macros'. */
static const char *
tre_expand_macro(const char *s)
{
	int i;
	for (i = 0; tre_macros[i].c && tre_macros[i].c != *s; i++)
		;
	return tre_macros[i].expansion;
}

static int
tre_compare_lit(const void *a, const void *b)
{
	const tre_literal_t *const *la = a;
	const tre_literal_t *const *lb = b;
	/* assumes the range of valid code_min is < INT_MAX */
	return la[0]->code_min - lb[0]->code_min;
}

struct literals {
	tre_mem_t mem;
	tre_literal_t **a;
	int len;
	int cap;
};

static tre_literal_t *
tre_new_lit(struct literals *p)
{
	tre_literal_t **a;
	if (p->len >= p->cap) {
		if (p->cap >= 1 << 15)
			return 0;
		p->cap *= 2;
		a = xrealloc(p->a, p->cap * sizeof *p->a);
		if (!a)
			return 0;
		p->a = a;
	}
	a = p->a + p->len++;
	*a = tre_mem_calloc(p->mem, sizeof **a);
	return *a;
}

static int
add_icase_literals(struct literals *ls, int min, int max)
{
	tre_literal_t *lit;
	int b, e, c;
	for (c = min; c <= max;) {
		/* assumes islower(c) and isupper(c) are exclusive
		   and toupper(c)!=c if islower(c).
		   multiple opposite case characters are not supported */
		if (tre_islower(c)) {
			b = e = tre_toupper(c);
			for (c++, e++; c <= max; c++, e++)
				if (tre_toupper(c) != e)
					break;
		} else if (tre_isupper(c)) {
			b = e = tre_tolower(c);
			for (c++, e++; c <= max; c++, e++)
				if (tre_tolower(c) != e)
					break;
		} else {
			c++;
			continue;
		}
		lit = tre_new_lit(ls);
		if (!lit)
			return -1;
		lit->code_min = b;
		lit->code_max = e - 1;
		lit->position = -1;
	}
	return 0;
}

/* Maximum number of character classes in a negated bracket expression. */
#define MAX_NEG_CLASSES 64

struct neg {
	int negate;
	int len;
	tre_ctype_t a[MAX_NEG_CLASSES];
};

/* Maximum number of collating elements of several characters in a bracket expression. */
#define MAX_ELEMENTS 64

/*
 * The collating elements of several characters in a bracket expression.  Each
 * is a sequence of code points, taken from the memory of the parse.
 */
struct elements {
	int len;
	int count[MAX_ELEMENTS];
	uint32_t *chars[MAX_ELEMENTS];
};

/*
 * Reads "[.name.]" or "[=name=]" at s (which points at the opening bracket).
 * The name has at least one byte, so a ']' or the delimiter itself can be
 * named.  Returns the position after the closing bracket, or 0 if it does
 * not close.
 */
static const char *
parse_coll_name(const char *s, const char **name, size_t *len)
{
	const char *p;

	if (!s[2])
		return 0;
	for (p = s + 3; *p; p++) {
		if (p[0] == s[1] && p[1] == ']') {
			*name = s + 2;
			*len = p - (s + 2);
			return p + 2;
		}
	}
	return 0;
}

/*
 * Reads the characters a "[.name.]" or "[=name=]" stands for.  A name of one
 * character is that character; a longer name is a collating element of the
 * locale in use.  Returns REG_ECOLLATE if the locale has no such element.
 */
static reg_errcode_t
parse_coll_symbol(const char *s, const char **next, uint32_t *seq, size_t *n)
{
	const char *name;
	size_t len;

	*next = parse_coll_name(s, &name, &len);
	if (!*next)
		return REG_EBRACK;
	if (__zed_collate_symbol(0, name, len, seq, n) < 0)
		return REG_ECOLLATE;
	return REG_OK;
}

/* Adds the code points of a collating element of several characters. */
static reg_errcode_t
add_element(tre_parse_ctx_t *ctx, struct elements *els, const uint32_t *seq,
	    size_t n)
{
	uint32_t *copy;

	if (els->len >= MAX_ELEMENTS)
		return REG_ESPACE;
	copy = tre_mem_alloc(ctx->mem, n * sizeof *copy);
	if (!copy)
		return REG_ESPACE;
	memcpy(copy, seq, n * sizeof *copy);
	els->count[els->len] = (int)n;
	els->chars[els->len++] = copy;
	return REG_OK;
}

/* Adds a single code point to a bracket expression. */
static reg_errcode_t
add_code(tre_parse_ctx_t *ctx, struct literals *ls, int min, int max)
{
	tre_literal_t *lit = tre_new_lit(ls);

	if (!lit)
		return REG_ESPACE;
	lit->code_min = min;
	lit->code_max = max;
	lit->class = 0;
	lit->position = -1;
	if (ctx->cflags & REG_ICASE)
		if (add_icase_literals(ls, min, max))
			return REG_ESPACE;
	return REG_OK;
}

// TODO: parse bracket into a set of non-overlapping [lo,hi] ranges

/*
bracket grammar:
Bracket  =  '[' List ']'  |  '[^' List ']'
List     =  Term  |  List Term
Term     =  Char  |  Range  |  Chclass  |  Eqclass
Range    =  Char '-' Char  |  Char '-' '-'
Char     =  Coll  |  coll_single
Meta     =  ']'  |  '-'
Coll     =  '[.' coll_single '.]'  |  '[.' coll_multi '.]'  |  '[.' Meta '.]'
Eqclass  =  '[=' coll_single '=]'  |  '[=' coll_multi '=]'
Chclass  =  '[:' class ':]'

coll_single is a single char collating element but it can be
 '-' only at the beginning or end of a List and
 ']' only at the beginning of a List and
 '^' anywhere except after the openning '['
*/

static reg_errcode_t
parse_bracket_terms(tre_parse_ctx_t *ctx, const char *s, struct literals *ls,
		    struct neg *neg, struct elements *els)
{
	const char *start = s;
	tre_ctype_t class;
	int min, max;
	wchar_t wc;
	int len;
	reg_errcode_t err;
	uint32_t seq[ZED_COLLATE_ELEMENT_CHARS_MAX];
	uint32_t equiv[ZED_COLLATE_EQUIV_MAX];
	size_t n;
	int i;

	for (;;) {
		class = 0;
		len = mbtowc(&wc, s, -1);
		if (len <= 0)
			return *s ? REG_BADPAT : REG_EBRACK;
		if (*s == ']' && s != start) {
			ctx->s = s + 1;
			return REG_OK;
		}
		if (*s == '-' && s != start && s[1] != ']' &&
		    /* extension: [a-z--@] is accepted as [a-z]|[--@] */
		    (s[1] != '-' || s[2] == ']'))
			return REG_ERANGE;
		if (*s == '[' && s[1] == '=') {
			/*
			 * An equivalence class: every character with the weight
			 * of the named one at the first level of the locale.  An
			 * element of several characters stands for itself; in a
			 * negated list it is left out, because the list matches
			 * one character (XBD 9.3.5 leaves open whether a
			 * negated list matches a multi-character element).
			 */
			err = parse_coll_symbol(s, &s, seq, &n);
			if (err != REG_OK)
				return err;
			if (n > 1) {
				if (!neg->negate) {
					err = add_element(ctx, els, seq, n);
					if (err != REG_OK)
						return err;
				}
				continue;
			}
			n = __zed_collate_equiv(0, seq[0], equiv,
						ZED_COLLATE_EQUIV_MAX);
			for (i = 0; i < (int)n; i++) {
				err = add_code(ctx, ls, equiv[i], equiv[i]);
				if (err != REG_OK)
					return err;
			}
			continue;
		}
		if (*s == '[' && s[1] == ':') {
			char tmp[CHARCLASS_NAME_MAX + 1];
			s += 2;
			for (len = 0; len < CHARCLASS_NAME_MAX && s[len];
			     len++) {
				if (s[len] == ':') {
					memcpy(tmp, s, len);
					tmp[len] = 0;
					class = tre_ctype(tmp);
					break;
				}
			}
			if (!class || s[len + 1] != ']')
				return REG_ECTYPE;
			min = 0;
			max = TRE_CHAR_MAX;
			s += len + 2;
		} else {
			if (*s == '[' && s[1] == '.') {
				/*
				 * A collating symbol.  One character may start
				 * a range.  An element of several characters
				 * stands for itself (and is left out of a
				 * negated list, as above).
				 */
				err = parse_coll_symbol(s, &s, seq, &n);
				if (err != REG_OK)
					return err;
				if (n > 1) {
					if (!neg->negate) {
						err = add_element(ctx, els, seq,
								  n);
						if (err != REG_OK)
							return err;
					}
					continue;
				}
				min = max = seq[0];
			} else {
				min = max = wc;
				s += len;
			}
			if (*s == '-' && s[1] != ']') {
				s++;
				if (*s == '[' && s[1] == '.') {
					err = parse_coll_symbol(s, &s, seq, &n);
					if (err != REG_OK)
						return err;
					if (n > 1)
						return REG_ERANGE;
					max = seq[0];
				} else {
					len = mbtowc(&wc, s, -1);
					max = wc;
					if (len <= 0)
						return REG_ERANGE;
					s += len;
				}
				/* The range is by code point: XBD 9.3.5 leaves
				   the order of a range outside the POSIX
				   locale unspecified. */
				if (min > max)
					return REG_ERANGE;
			}
		}

		if (class && neg->negate) {
			if (neg->len >= MAX_NEG_CLASSES)
				return REG_ESPACE;
			neg->a[neg->len++] = class;
		} else {
			tre_literal_t *lit = tre_new_lit(ls);
			if (!lit)
				return REG_ESPACE;
			lit->code_min = min;
			lit->code_max = max;
			lit->class = class;
			lit->position = -1;

			/* Add opposite-case codepoints if REG_ICASE is present.
			   It seems that POSIX requires that bracket negation
			   should happen before case-folding, but most practical
			   implementations do it the other way around. Changing
			   the order would need efficient representation of
			   case-fold ranges and bracket range sets even with
			   simple patterns so this is ok for now. */
			if (ctx->cflags & REG_ICASE && !class)
				if (add_icase_literals(ls, min, max))
					return REG_ESPACE;
		}
	}
}

/*
 * Sorts the ranges of a bracket expression and joins those that overlap or
 * touch.  Without regard to case a wide range has hundreds of ranges of the
 * other case, nearly all of them inside it.
 */
static void
tre_join_ranges(struct literals *ls)
{
	tre_literal_t *lit, *last = 0;
	int i, kept = 0;

	qsort(ls->a, ls->len, sizeof *ls->a, tre_compare_lit);
	for (i = 0; i < ls->len; i++) {
		lit = ls->a[i];

		/* A class is a test on the characters of its range, so it stays as it is. */
		if (!lit->class && last && lit->code_min <= last->code_max + 1) {
			last->code_max = MAX(last->code_max, lit->code_max);
			continue;
		}
		if (!lit->class)
			last = lit;
		ls->a[kept++] = lit;
	}
	ls->len = kept;
}

static reg_errcode_t
parse_bracket(tre_parse_ctx_t *ctx, const char *s)
{
	int i, max, min, negmax, negmin;
	tre_ast_node_t *node = 0, *n;
	/* Unions of 1, 2, 4 and so on literals; the array of literals has at most 1 << 15 of them. */
	tre_ast_node_t *part[17] = {0};
	tre_ctype_t *nc = 0;
	tre_literal_t *lit;
	struct literals ls;
	struct neg neg;
	struct elements els;
	reg_errcode_t err;
	int j;

	els.len = 0;
	ls.mem = ctx->mem;
	ls.len = 0;
	ls.cap = 32;
	ls.a = xmalloc(ls.cap * sizeof *ls.a);
	if (!ls.a)
		return REG_ESPACE;
	neg.len = 0;
	neg.negate = *s == '^';
	if (neg.negate)
		s++;

	err = parse_bracket_terms(ctx, s, &ls, &neg, &els);
	if (err != REG_OK)
		goto parse_bracket_done;

	if (neg.negate) {
		/*
		 * With REG_NEWLINE, POSIX requires that newlines are not
		 * matched by any form of a non-matching list.
		 */
		if (ctx->cflags & REG_NEWLINE) {
			lit = tre_new_lit(&ls);
			if (!lit) {
				err = REG_ESPACE;
				goto parse_bracket_done;
			}
			lit->code_min = '\n';
			lit->code_max = '\n';
			lit->position = -1;
		}
	}
	tre_join_ranges(&ls);

	if (neg.negate) {
		/* extra lit for the last negated range */
		lit = tre_new_lit(&ls);
		if (!lit) {
			err = REG_ESPACE;
			goto parse_bracket_done;
		}
		lit->code_min = TRE_CHAR_MAX + 1;
		lit->code_max = TRE_CHAR_MAX + 1;
		lit->position = -1;
		/* negated classes */
		if (neg.len) {
			nc = tre_mem_alloc(ctx->mem,
					   (neg.len + 1) * sizeof *neg.a);
			if (!nc) {
				err = REG_ESPACE;
				goto parse_bracket_done;
			}
			memcpy(nc, neg.a, neg.len * sizeof *neg.a);
			nc[neg.len] = 0;
		}
	}

	/* Build a union of the items in the array, negated if necessary.  Each
	   union copies the positions of its items, so the tree is kept flat. */
	negmax = negmin = 0;
	for (i = 0; i < ls.len; i++) {
		lit = ls.a[i];
		min = lit->code_min;
		max = lit->code_max;
		if (neg.negate) {
			if (min <= negmin) {
				/* Overlap. */
				negmin = MAX(max + 1, negmin);
				continue;
			}
			negmax = min - 1;
			lit->code_min = negmin;
			lit->code_max = negmax;
			negmin = max + 1;
		}
		lit->position = ctx->position;
		lit->neg_classes = nc;
		n = tre_ast_new_node(ctx->mem, LITERAL, lit);
		for (j = 0; n && part[j]; j++) {
			n = tre_ast_new_union(ctx->mem, part[j], n);
			part[j] = 0;
		}
		if (!n) {
			err = REG_ESPACE;
			goto parse_bracket_done;
		}
		part[j] = n;
	}
	for (j = 0; j < (int)(sizeof(part) / sizeof(part[0])); j++) {
		if (!part[j])
			continue;
		node = tre_ast_new_union(ctx->mem, node, part[j]);
		if (!node) {
			err = REG_ESPACE;
			goto parse_bracket_done;
		}
	}

	/*
	 * A bracket that has single characters takes one position for all of
	 * them.  Each collating element of several characters is a
	 * catenation of literals, a position for each, in a union with the
	 * rest.  The bracket's own position is taken before them.
	 */
	if (err == REG_OK && node)
		ctx->position++;
	for (i = 0; err == REG_OK && i < els.len; i++) {
		tre_ast_node_t *seq = 0;

		for (j = 0; j < els.count[i]; j++) {
			n = tre_ast_new_literal(ctx->mem, els.chars[i][j],
						els.chars[i][j],
						ctx->position++);
			seq = tre_ast_new_catenation(ctx->mem, seq, n);
			if (!n || !seq) {
				err = REG_ESPACE;
				break;
			}
		}
		if (err == REG_OK) {
			node = tre_ast_new_union(ctx->mem, node, seq);
			if (!node)
				err = REG_ESPACE;
		}
	}

parse_bracket_done:
	xfree(ls.a);
	if (err != REG_OK)
		ctx->position++;
	ctx->n = node;
	return err;
}

static const char *
parse_dup_count(const char *s, int *n)
{
	*n = -1;
	if (!isdigit(*s))
		return s;
	*n = 0;
	for (;;) {
		*n = 10 * *n + (*s - '0');
		s++;
		if (!isdigit(*s) || *n > RE_DUP_MAX)
			break;
	}
	return s;
}

static const char *
parse_dup(const char *s, int ere, int *pmin, int *pmax)
{
	int min, max;

	s = parse_dup_count(s, &min);
	if (*s == ',')
		s = parse_dup_count(s + 1, &max);
	else
		max = min;

	if ((max < min && max >= 0) || max > RE_DUP_MAX || min > RE_DUP_MAX ||
	    min < 0 || (!ere && *s++ != '\\') || *s++ != '}')
		return 0;
	*pmin = min;
	*pmax = max;
	return s;
}

static int
hexval(unsigned c)
{
	if (c - '0' < 10)
		return c - '0';
	c |= 32;
	if (c - 'a' < 6)
		return c - 'a' + 10;
	return -1;
}

static reg_errcode_t
marksub(tre_parse_ctx_t *ctx, tre_ast_node_t *node, int subid)
{
	if (node->submatch_id >= 0) {
		tre_ast_node_t *n =
		    tre_ast_new_literal(ctx->mem, EMPTY, -1, -1);
		if (!n)
			return REG_ESPACE;
		n = tre_ast_new_catenation(ctx->mem, n, node);
		if (!n)
			return REG_ESPACE;
		n->num_submatches = node->num_submatches;
		node = n;
	}
	node->submatch_id = subid;
	node->num_submatches++;
	ctx->n = node;
	if (subid < 10)
		ctx->backref_ok |= 1 << subid;
	return REG_OK;
}

/*
BRE grammar:
Regex  =  Branch  |  '^'  |  '$'  |  '^$'  |  '^' Branch  |  Branch '$'  |  '^'
Branch '$' Branch =  Atom  |  Branch Atom Atom   =  char  |  quoted_char  |  '.'
|  Bracket  |  Atom Dup  |  '\(' Branch '\)'  |  back_ref Dup    =  '*'  |  '\{'
Count '\}'  |  '\{' Count ',\}'  |  '\{' Count ',' Count '\}'

(leading ^ and trailing $ in a sub expr may be an anchor or literal as well)

ERE grammar:
Regex  =  Branch  |  Regex '|' Branch
Branch =  Atom  |  Branch Atom
Atom   =  char  |  quoted_char  |  '.'  |  Bracket  |  Atom Dup  |  '(' Regex
')'  |  '^'  |  '$' Dup    =  '*'  |  '+'  |  '?'  |  '{' Count '}'  |  '{'
Count ',}'  |  '{' Count ',' Count '}'

(a*+?, ^*, $+, \X, {, (|a) are unspecified)
*/

static reg_errcode_t
parse_atom(tre_parse_ctx_t *ctx, const char *s)
{
	int len, ere = ctx->cflags & REG_EXTENDED;
	const char *p;
	tre_ast_node_t *node;
	wchar_t wc;
	switch (*s) {
	case '[':
		return parse_bracket(ctx, s + 1);
	case '\\':
		p = tre_expand_macro(s + 1);
		if (p) {
			/* assume \X expansion is a single atom */
			reg_errcode_t err = parse_atom(ctx, p);
			ctx->s = s + 2;
			return err;
		}
		/* extensions: \b, \B, \<, \>, \xHH \x{HHHH} */
		switch (*++s) {
		case 0:
			return REG_EESCAPE;
		case 'b':
			node = tre_ast_new_literal(ctx->mem, ASSERTION,
						   ASSERT_AT_WB, -1);
			break;
		case 'B':
			node = tre_ast_new_literal(ctx->mem, ASSERTION,
						   ASSERT_AT_WB_NEG, -1);
			break;
		case '<':
			node = tre_ast_new_literal(ctx->mem, ASSERTION,
						   ASSERT_AT_BOW, -1);
			break;
		case '>':
			node = tre_ast_new_literal(ctx->mem, ASSERTION,
						   ASSERT_AT_EOW, -1);
			break;
		case 'x':
			s++;
			int i, v = 0, c;
			len = 2;
			if (*s == '{') {
				len = 8;
				s++;
			}
			for (i = 0; i < len && v < 0x110000; i++) {
				c = hexval(s[i]);
				if (c < 0)
					break;
				v = 16 * v + c;
			}
			s += i;
			if (len == 8) {
				if (*s != '}')
					return REG_EBRACE;
				s++;
			}
			node = tre_ast_new_literal(ctx->mem, v, v,
						   ctx->position++);
			s--;
			break;
		case '{':
		case '+':
		case '?':
			/* extension: treat \+, \? as repetitions in BRE */
			/* reject repetitions after empty expression in BRE */
			if (!ere)
				return REG_BADRPT;
		case '|':
			/* extension: treat \| as alternation in BRE */
			if (!ere) {
				node = tre_ast_new_literal(ctx->mem, EMPTY, -1,
							   -1);
				s--;
				goto end;
			}
			/* fallthrough */
		default:
			if ((unsigned)*s - '1' < 9) {
				/* back reference (in an ERE too, as in glibc) */
				int val = *s - '0';
				if (!(ctx->backref_ok & 1 << val))
					return REG_ESUBREG;
				node = tre_ast_new_literal(
				    ctx->mem, BACKREF, val, ctx->position++);
				ctx->max_backref = MAX(val, ctx->max_backref);
			} else {
				/* extension: accept unknown escaped char
				   as a literal */
				goto parse_literal;
			}
		}
		s++;
		break;
	case '.':
		if (ctx->cflags & REG_NEWLINE) {
			tre_ast_node_t *tmp1, *tmp2;
			tmp1 = tre_ast_new_literal(ctx->mem, 0, '\n' - 1,
						   ctx->position++);
			tmp2 = tre_ast_new_literal(
			    ctx->mem, '\n' + 1, TRE_CHAR_MAX, ctx->position++);
			if (tmp1 && tmp2)
				node = tre_ast_new_union(ctx->mem, tmp1, tmp2);
			else
				node = 0;
		} else {
			node = tre_ast_new_literal(ctx->mem, 0, TRE_CHAR_MAX,
						   ctx->position++);
		}
		s++;
		break;
	case '^':
		/* '^' has a special meaning everywhere in EREs, and at
		 * beginning of BRE. */
		if (!ere && s != ctx->start)
			goto parse_literal;
		node =
		    tre_ast_new_literal(ctx->mem, ASSERTION, ASSERT_AT_BOL, -1);
		s++;
		break;
	case '$':
		/* '$' is special everywhere in EREs, and at the end of a BRE
		 * subexpression. */
		if (!ere && s[1] &&
		    (s[1] != '\\' || (s[2] != ')' && s[2] != '|')))
			goto parse_literal;
		node =
		    tre_ast_new_literal(ctx->mem, ASSERTION, ASSERT_AT_EOL, -1);
		s++;
		break;
	case '*':
	case '{':
	case '+':
	case '?':
		/* reject repetitions after empty expression in ERE */
		if (ere)
			return REG_BADRPT;
	case '|':
		if (!ere)
			goto parse_literal;
	case 0:
		node = tre_ast_new_literal(ctx->mem, EMPTY, -1, -1);
		break;
	default:
	parse_literal:
		len = mbtowc(&wc, s, -1);
		if (len < 0)
			return REG_BADPAT;
		if (ctx->cflags & REG_ICASE &&
		    (tre_isupper(wc) || tre_islower(wc))) {
			tre_ast_node_t *tmp1, *tmp2;
			/* multiple opposite case characters are not supported
			 */
			tmp1 =
			    tre_ast_new_literal(ctx->mem, tre_toupper(wc),
						tre_toupper(wc), ctx->position);
			tmp2 =
			    tre_ast_new_literal(ctx->mem, tre_tolower(wc),
						tre_tolower(wc), ctx->position);
			if (tmp1 && tmp2)
				node = tre_ast_new_union(ctx->mem, tmp1, tmp2);
			else
				node = 0;
		} else {
			node = tre_ast_new_literal(ctx->mem, wc, wc,
						   ctx->position);
		}
		ctx->position++;
		s += len;
		break;
	}
end:
	if (!node)
		return REG_ESPACE;
	ctx->n = node;
	ctx->s = s;
	return REG_OK;
}

#define PUSHPTR(err, s, v)                                                     \
	do {                                                                   \
		if ((err = tre_stack_push_voidptr(s, v)) != REG_OK)            \
			return err;                                            \
	} while (0)

#define PUSHINT(err, s, v)                                                     \
	do {                                                                   \
		if ((err = tre_stack_push_int(s, v)) != REG_OK)                \
			return err;                                            \
	} while (0)

static reg_errcode_t
tre_parse(tre_parse_ctx_t *ctx)
{
	tre_ast_node_t *nbranch = 0, *nunion = 0;
	int ere = ctx->cflags & REG_EXTENDED;
	const char *s = ctx->start;
	int subid = 0;
	int depth = 0;
	reg_errcode_t err;
	tre_stack_t *stack = ctx->stack;

	PUSHINT(err, stack, subid++);
	for (;;) {
		if ((!ere && *s == '\\' && s[1] == '(') || (ere && *s == '(')) {
			PUSHPTR(err, stack, nunion);
			PUSHPTR(err, stack, nbranch);
			PUSHINT(err, stack, subid++);
			s++;
			if (!ere)
				s++;
			depth++;
			nbranch = nunion = 0;
			ctx->start = s;
			continue;
		}
		if ((!ere && *s == '\\' && s[1] == ')') ||
		    (ere && *s == ')' && depth)) {
			ctx->n = tre_ast_new_literal(ctx->mem, EMPTY, -1, -1);
			if (!ctx->n)
				return REG_ESPACE;
		} else {
			err = parse_atom(ctx, s);
			if (err != REG_OK)
				return err;
			s = ctx->s;
		}

	parse_iter:
		for (;;) {
			int min, max;

			if (*s != '\\' && *s != '*') {
				if (!ere)
					break;
				if (*s != '+' && *s != '?' && *s != '{')
					break;
			}
			if (*s == '\\' && ere)
				break;
			/* extension: treat \+, \? as repetitions in BRE */
			if (*s == '\\' && s[1] != '+' && s[1] != '?' &&
			    s[1] != '{')
				break;
			if (*s == '\\')
				s++;

			/* handle ^* at the start of a BRE. */
			if (!ere && s == ctx->start + 1 && s[-1] == '^')
				break;

			/* extension: multiple consecutive *+?{,} is
			   unspecified, but (a+)+ has to be supported so
			   accepting a++ makes sense, note however that the
			   RE_DUP_MAX limit can be circumvented: (a{255}){255}
			   uses a lot of memory.. */
			if (*s == '{') {
				s = parse_dup(s + 1, ere, &min, &max);
				if (!s)
					return REG_BADBR;
			} else {
				min = 0;
				max = -1;
				if (*s == '+')
					min = 1;
				if (*s == '?')
					max = 1;
				s++;
			}
			if (max == 0)
				ctx->n = tre_ast_new_literal(ctx->mem, EMPTY,
							     -1, -1);
			else
				/* REG_MINIMAL (POSIX.1-2024): every repetition matches as little as it can. */
				ctx->n = tre_ast_new_iter(ctx->mem, ctx->n, min,
							  max, (ctx->cflags & REG_MINIMAL) != 0);
			if (!ctx->n)
				return REG_ESPACE;
		}

		nbranch = tre_ast_new_catenation(ctx->mem, nbranch, ctx->n);
		if (!nbranch)
			return REG_ESPACE;
		if ((ere && *s == '|') || (ere && *s == ')' && depth) ||
		    (!ere && *s == '\\' && s[1] == ')') ||
		    /* extension: treat \| as alternation in BRE */
		    (!ere && *s == '\\' && s[1] == '|') || !*s) {
			/* extension: empty branch is unspecified (), (|a), (a|)
			   here they are not rejected but match on empty string
			 */
			int c = *s;
			nunion = tre_ast_new_union(ctx->mem, nunion, nbranch);
			if (!nunion)
				return REG_ESPACE;
			nbranch = 0;

			if (c == '\\' && s[1] == '|') {
				s += 2;
				ctx->start = s;
			} else if (c == '|') {
				s++;
				ctx->start = s;
			} else {
				if (c == '\\') {
					if (!depth)
						return REG_EPAREN;
					s += 2;
				} else if (c == ')')
					s++;
				depth--;
				err = marksub(ctx, nunion,
					      tre_stack_pop_int(stack));
				if (err != REG_OK)
					return err;
				if (!c && depth < 0) {
					ctx->submatch_id = subid;
					return REG_OK;
				}
				if (!c || depth < 0)
					return REG_EPAREN;
				nbranch = tre_stack_pop_voidptr(stack);
				nunion = tre_stack_pop_voidptr(stack);
				goto parse_iter;
			}
		}
	}
}

/***********************************************************************
 from tre-compile.c
***********************************************************************/

/*
  TODO:
   - Fix tre_ast_to_tnfa() to recurse using a stack instead of recursive
     function calls.
*/

/*
 * Makes every chain of catenations lean to the right: (ab)c becomes a(bc).
 *
 * The tag at the boundary of a catenation is compared before the tags inside
 * its two children.  With the chain leaning to the right the boundary after
 * the first item is therefore compared first, then the one after the second,
 * which is the POSIX rule that each subpattern, from left to right, takes the
 * longest string it can.  A marked catenation is a subexpression with a
 * boundary of its own, so it stays one item of the chain.
 */
static reg_errcode_t
tre_lean_right(tre_stack_t *stack, tre_ast_node_t *tree)
{
	int bottom;

	/* Visits every node of the tree, each parent before its children. */
	bottom = tre_stack_num_objects(stack);
	STACK_PUSHR(stack, voidptr, tree);
	while (tre_stack_num_objects(stack) > bottom) {
		tre_ast_node_t *node, *inner;
		tre_catenation_t *outer_cat, *inner_cat;
		tre_union_t *uni;
		tre_iteration_t *iter;

		node = tre_stack_pop_voidptr(stack);
		switch (node->type) {
		case CATENATION:
			/* Moves the last item of the left chain over to the right, until one item is left there. */
			outer_cat = node->obj;
			inner = outer_cat->left;
			while (inner->type == CATENATION && inner->submatch_id < 0) {
				inner_cat = inner->obj;
				outer_cat->left = inner_cat->left;
				inner_cat->left = inner_cat->right;
				inner_cat->right = outer_cat->right;
				inner->num_submatches = inner_cat->left->num_submatches + inner_cat->right->num_submatches;
				outer_cat->right = inner;
				inner = outer_cat->left;
			}

			STACK_PUSHR(stack, voidptr, outer_cat->right);
			STACK_PUSHR(stack, voidptr, outer_cat->left);
			break;
		case UNION:
			uni = node->obj;
			STACK_PUSHR(stack, voidptr, uni->right);
			STACK_PUSHR(stack, voidptr, uni->left);
			break;
		case ITERATION:
			iter = node->obj;
			STACK_PUSHR(stack, voidptr, iter->arg);
			break;
		default:
			break;
		}
	}

	return REG_OK;
}

/*
  Algorithms to setup tags so that submatch addressing can be done.
*/

/* Inserts a catenation node to the root of the tree given in `node'.
   As the left child a new tag with number `tag_id' to `node' is added,
   and the right child is the old root. */
static reg_errcode_t
tre_add_tag_left(tre_mem_t mem, tre_ast_node_t *node, int tag_id)
{
	tre_catenation_t *c;

	c = tre_mem_alloc(mem, sizeof(*c));
	if (c == NULL)
		return REG_ESPACE;
	c->left = tre_ast_new_literal(mem, TAG, tag_id, -1);
	if (c->left == NULL)
		return REG_ESPACE;
	c->right = tre_mem_alloc(mem, sizeof(tre_ast_node_t));
	if (c->right == NULL)
		return REG_ESPACE;

	c->right->obj = node->obj;
	c->right->type = node->type;
	c->right->nullable = -1;
	c->right->submatch_id = -1;
	c->right->firstpos = NULL;
	c->right->lastpos = NULL;
	c->right->empty_paths = NULL;
	c->right->num_empty_paths = 0;
	c->right->num_tags = 0;
	c->right->num_submatches = 0;
	node->obj = c;
	node->type = CATENATION;
	return REG_OK;
}

/* Inserts a catenation node to the root of the tree given in `node'.
   As the right child a new tag with number `tag_id' to `node' is added,
   and the left child is the old root. */
static reg_errcode_t
tre_add_tag_right(tre_mem_t mem, tre_ast_node_t *node, int tag_id)
{
	tre_catenation_t *c;

	c = tre_mem_alloc(mem, sizeof(*c));
	if (c == NULL)
		return REG_ESPACE;
	c->right = tre_ast_new_literal(mem, TAG, tag_id, -1);
	if (c->right == NULL)
		return REG_ESPACE;
	c->left = tre_mem_alloc(mem, sizeof(tre_ast_node_t));
	if (c->left == NULL)
		return REG_ESPACE;

	c->left->obj = node->obj;
	c->left->type = node->type;
	c->left->nullable = -1;
	c->left->submatch_id = -1;
	c->left->firstpos = NULL;
	c->left->lastpos = NULL;
	c->left->empty_paths = NULL;
	c->left->num_empty_paths = 0;
	c->left->num_tags = 0;
	c->left->num_submatches = 0;
	node->obj = c;
	node->type = CATENATION;
	return REG_OK;
}

typedef enum {
	ADDTAGS_RECURSE,
	ADDTAGS_AFTER_ITERATION,
	ADDTAGS_AFTER_UNION_LEFT,
	ADDTAGS_AFTER_UNION_RIGHT,
	ADDTAGS_AFTER_CAT_LEFT,
	ADDTAGS_AFTER_CAT_RIGHT,
	ADDTAGS_SET_SUBMATCH_END
} tre_addtags_symbol_t;

typedef struct {
	int tag;
	int next_tag;
} tre_tag_states_t;

/* Go through `regset' and set submatch data for submatches that are
   using this tag. */
static void
tre_purge_regset(int *regset, tre_tnfa_t *tnfa, int tag)
{
	int i;

	for (i = 0; regset[i] >= 0; i++) {
		int id = regset[i] / 2;
		int start = !(regset[i] % 2);
		if (start)
			tnfa->submatch_data[id].so_tag = tag;
		else
			tnfa->submatch_data[id].eo_tag = tag;
	}
	regset[0] = -1;
}

/* Adds tags to appropriate locations in the parse tree in `tree', so that
   subexpressions marked for submatch addressing can be traced. */
static reg_errcode_t
tre_add_tags(tre_mem_t mem, tre_stack_t *stack, tre_ast_node_t *tree,
	     tre_tnfa_t *tnfa)
{
	reg_errcode_t status = REG_OK;
	tre_addtags_symbol_t symbol;
	tre_ast_node_t *node =
	    tree; /* Tree node we are currently looking at. */
	int bottom = tre_stack_num_objects(stack);
	/* True for first pass (counting number of needed tags) */
	int first_pass = (mem == NULL || tnfa == NULL);
	int *regset, *orig_regset;
	int num_tags = 0;     /* Total number of tags. */
	int num_minimals = 0; /* Number of special minimal tags. */
	int tag = 0;	      /* The tag that is to be added next. */
	int next_tag = 1;     /* Next tag to use after this one. */
	int *parents;	      /* Stack of submatches the current submatch is
				 contained in. */
	int minimal_tag =
	    -1; /* Tag that marks the beginning of a minimal match. */
	tre_tag_states_t *saved_states;

	tre_tag_direction_t direction = TRE_TAG_MINIMIZE;
	if (!first_pass) {
		tnfa->end_tag = 0;
		tnfa->minimal_tags[0] = -1;
	}

	regset = xmalloc(sizeof(*regset) * ((tnfa->num_submatches + 1) * 2));
	if (regset == NULL)
		return REG_ESPACE;
	regset[0] = -1;
	orig_regset = regset;

	parents = xmalloc(sizeof(*parents) * (tnfa->num_submatches + 1));
	if (parents == NULL) {
		xfree(regset);
		return REG_ESPACE;
	}
	parents[0] = -1;

	saved_states =
	    xmalloc(sizeof(*saved_states) * (tnfa->num_submatches + 1));
	if (saved_states == NULL) {
		xfree(regset);
		xfree(parents);
		return REG_ESPACE;
	} else {
		unsigned int i;
		for (i = 0; i <= tnfa->num_submatches; i++)
			saved_states[i].tag = -1;
	}

	STACK_PUSH(stack, voidptr, node);
	STACK_PUSH(stack, int, ADDTAGS_RECURSE);

	while (tre_stack_num_objects(stack) > bottom) {
		if (status != REG_OK)
			break;

		symbol = (tre_addtags_symbol_t)tre_stack_pop_int(stack);
		switch (symbol) {

		case ADDTAGS_SET_SUBMATCH_END: {
			int id = tre_stack_pop_int(stack);
			int i;

			/* Add end of this submatch to regset. */
			for (i = 0; regset[i] >= 0; i++)
				;
			regset[i] = id * 2 + 1;
			regset[i + 1] = -1;

			/* Pop this submatch from the parents stack. */
			for (i = 0; parents[i] >= 0; i++)
				;
			parents[i - 1] = -1;
			break;
		}

		case ADDTAGS_RECURSE:
			node = tre_stack_pop_voidptr(stack);

			if (node->submatch_id >= 0) {
				int id = node->submatch_id;
				int i;

				/* Add start of this submatch to regset. */
				for (i = 0; regset[i] >= 0; i++)
					;
				regset[i] = id * 2;
				regset[i + 1] = -1;

				if (!first_pass) {
					for (i = 0; parents[i] >= 0; i++)
						;
					tnfa->submatch_data[id].parents = NULL;
					if (i > 0) {
						int *p = xmalloc(sizeof(*p) *
								 (i + 1));
						if (p == NULL) {
							status = REG_ESPACE;
							break;
						}
						assert(tnfa->submatch_data[id]
							   .parents == NULL);
						tnfa->submatch_data[id]
						    .parents = p;
						for (i = 0; parents[i] >= 0;
						     i++)
							p[i] = parents[i];
						p[i] = -1;
					}
				}

				/* Add end of this submatch to regset after
				   processing this node. */
				STACK_PUSHX(stack, int, node->submatch_id);
				STACK_PUSHX(stack, int,
					    ADDTAGS_SET_SUBMATCH_END);
			}

			switch (node->type) {
			case LITERAL: {
				tre_literal_t *lit = node->obj;

				if (!IS_SPECIAL(lit) || IS_BACKREF(lit)) {
					int i;
					if (regset[0] >= 0) {
						/* Regset is not empty, so add a
						   tag before the literal or
						   backref. */
						if (!first_pass) {
							status =
							    tre_add_tag_left(
								mem, node, tag);
							tnfa->tag_directions
							    [tag] = direction;
							if (minimal_tag >= 0) {
								for (
								    i = 0;
								    tnfa->minimal_tags
									[i] >=
								    0;
								    i++)
									;
								tnfa->minimal_tags
								    [i] = tag;
								tnfa->minimal_tags
								    [i + 1] =
								    minimal_tag;
								tnfa->minimal_tags
								    [i + 2] =
								    -1;
								minimal_tag =
								    -1;
								num_minimals++;
							}
							tre_purge_regset(
							    regset, tnfa, tag);
						} else {
							node->num_tags = 1;
						}

						regset[0] = -1;
						tag = next_tag;
						num_tags++;
						next_tag++;
					}
				} else {
					assert(!IS_TAG(lit));
				}
				break;
			}
			case CATENATION: {
				tre_catenation_t *cat = node->obj;
				tre_ast_node_t *left = cat->left;
				tre_ast_node_t *right = cat->right;
				int reserved_tag = -1;

				/* After processing right child. */
				STACK_PUSHX(stack, voidptr, node);
				STACK_PUSHX(stack, int,
					    ADDTAGS_AFTER_CAT_RIGHT);

				/* Process right child. */
				STACK_PUSHX(stack, voidptr, right);
				STACK_PUSHX(stack, int, ADDTAGS_RECURSE);

				/* After processing left child. */
				STACK_PUSHX(stack, int,
					    next_tag + left->num_tags);
				if (left->num_tags > 0 && right->num_tags > 0) {
					/* Reserve the next tag to the right
					 * child. */
					reserved_tag = next_tag;
					next_tag++;
				}
				STACK_PUSHX(stack, int, reserved_tag);
				STACK_PUSHX(stack, int, ADDTAGS_AFTER_CAT_LEFT);

				/* Process left child. */
				STACK_PUSHX(stack, voidptr, left);
				STACK_PUSHX(stack, int, ADDTAGS_RECURSE);

			} break;
			case ITERATION: {
				tre_iteration_t *iter = node->obj;

				if (first_pass) {
					STACK_PUSHX(stack, int,
						    regset[0] >= 0 ||
							iter->minimal);
				} else {
					STACK_PUSHX(stack, int, tag);
					STACK_PUSHX(stack, int, iter->minimal);
				}
				STACK_PUSHX(stack, voidptr, node);
				STACK_PUSHX(stack, int,
					    ADDTAGS_AFTER_ITERATION);

				STACK_PUSHX(stack, voidptr, iter->arg);
				STACK_PUSHX(stack, int, ADDTAGS_RECURSE);

				/* Regset is not empty, so add a tag here. */
				if (regset[0] >= 0 || iter->minimal) {
					if (!first_pass) {
						int i;
						status = tre_add_tag_left(
						    mem, node, tag);
						if (iter->minimal)
							tnfa->tag_directions
							    [tag] =
							    TRE_TAG_MAXIMIZE;
						else
							tnfa->tag_directions
							    [tag] = direction;
						if (minimal_tag >= 0) {
							for (i = 0;
							     tnfa->minimal_tags
								 [i] >= 0;
							     i++)
								;
							tnfa->minimal_tags[i] =
							    tag;
							tnfa->minimal_tags[i +
									   1] =
							    minimal_tag;
							tnfa->minimal_tags[i +
									   2] =
							    -1;
							minimal_tag = -1;
							num_minimals++;
						}
						tre_purge_regset(regset, tnfa,
								 tag);
					}

					regset[0] = -1;
					tag = next_tag;
					num_tags++;
					next_tag++;
				}
				direction = TRE_TAG_MINIMIZE;
			} break;
			case UNION: {
				tre_union_t *uni = node->obj;
				tre_ast_node_t *left = uni->left;
				tre_ast_node_t *right = uni->right;
				int left_tag;
				int right_tag;

				if (regset[0] >= 0) {
					left_tag = next_tag;
					right_tag = next_tag + 1;
				} else {
					left_tag = tag;
					right_tag = next_tag;
				}

				/* After processing right child. */
				STACK_PUSHX(stack, int, right_tag);
				STACK_PUSHX(stack, int, left_tag);
				STACK_PUSHX(stack, voidptr, regset);
				STACK_PUSHX(stack, int, regset[0] >= 0);
				STACK_PUSHX(stack, voidptr, node);
				STACK_PUSHX(stack, voidptr, right);
				STACK_PUSHX(stack, voidptr, left);
				STACK_PUSHX(stack, int,
					    ADDTAGS_AFTER_UNION_RIGHT);

				/* Process right child. */
				STACK_PUSHX(stack, voidptr, right);
				STACK_PUSHX(stack, int, ADDTAGS_RECURSE);

				/* After processing left child. */
				STACK_PUSHX(stack, int,
					    ADDTAGS_AFTER_UNION_LEFT);

				/* Process left child. */
				STACK_PUSHX(stack, voidptr, left);
				STACK_PUSHX(stack, int, ADDTAGS_RECURSE);

				/* Regset is not empty, so add a tag here. */
				if (regset[0] >= 0) {
					if (!first_pass) {
						int i;
						status = tre_add_tag_left(
						    mem, node, tag);
						tnfa->tag_directions[tag] =
						    direction;
						if (minimal_tag >= 0) {
							for (i = 0;
							     tnfa->minimal_tags
								 [i] >= 0;
							     i++)
								;
							tnfa->minimal_tags[i] =
							    tag;
							tnfa->minimal_tags[i +
									   1] =
							    minimal_tag;
							tnfa->minimal_tags[i +
									   2] =
							    -1;
							minimal_tag = -1;
							num_minimals++;
						}
						tre_purge_regset(regset, tnfa,
								 tag);
					}

					regset[0] = -1;
					tag = next_tag;
					num_tags++;
					next_tag++;
				}

				if (node->num_submatches > 0) {
					/* The next two tags are reserved for
					 * markers. */
					next_tag++;
					tag = next_tag;
					next_tag++;
				}

				break;
			}
			}

			if (node->submatch_id >= 0) {
				int i;
				/* Push this submatch on the parents stack. */
				for (i = 0; parents[i] >= 0; i++)
					;
				parents[i] = node->submatch_id;
				parents[i + 1] = -1;
			}

			break; /* end case: ADDTAGS_RECURSE */

		case ADDTAGS_AFTER_ITERATION: {
			int minimal = 0;
			int enter_tag;
			node = tre_stack_pop_voidptr(stack);
			if (first_pass) {
				node->num_tags = ((tre_iteration_t *)node->obj)
						     ->arg->num_tags +
						 tre_stack_pop_int(stack);
				minimal_tag = -1;
			} else {
				minimal = tre_stack_pop_int(stack);
				enter_tag = tre_stack_pop_int(stack);
				if (minimal)
					minimal_tag = enter_tag;
			}

			if (!first_pass) {
				if (minimal)
					direction = TRE_TAG_MINIMIZE;
				else
					direction = TRE_TAG_MAXIMIZE;
			}
			break;
		}

		case ADDTAGS_AFTER_CAT_LEFT: {
			int new_tag = tre_stack_pop_int(stack);
			next_tag = tre_stack_pop_int(stack);
			if (new_tag >= 0) {
				tag = new_tag;
			}
			break;
		}

		case ADDTAGS_AFTER_CAT_RIGHT:
			node = tre_stack_pop_voidptr(stack);
			if (first_pass)
				node->num_tags = ((tre_catenation_t *)node->obj)
						     ->left->num_tags +
						 ((tre_catenation_t *)node->obj)
						     ->right->num_tags;
			break;

		case ADDTAGS_AFTER_UNION_LEFT:
			/* Lift the bottom of the `regset' array so that when
			   processing the right operand the items currently in
			   the array are invisible.	 The original bottom was
			   saved at ADDTAGS_UNION and will be restored at
			   ADDTAGS_AFTER_UNION_RIGHT below. */
			while (*regset >= 0)
				regset++;
			break;

		case ADDTAGS_AFTER_UNION_RIGHT: {
			int added_tags, tag_left, tag_right;
			tre_ast_node_t *left = tre_stack_pop_voidptr(stack);
			tre_ast_node_t *right = tre_stack_pop_voidptr(stack);
			node = tre_stack_pop_voidptr(stack);
			added_tags = tre_stack_pop_int(stack);
			if (first_pass) {
				node->num_tags =
				    ((tre_union_t *)node->obj)->left->num_tags +
				    ((tre_union_t *)node->obj)
					->right->num_tags +
				    added_tags +
				    ((node->num_submatches > 0) ? 2 : 0);
			}
			regset = tre_stack_pop_voidptr(stack);
			tag_left = tre_stack_pop_int(stack);
			tag_right = tre_stack_pop_int(stack);

			/* Add tags after both children, the left child gets a
			   smaller tag than the right child.  This guarantees
			   that we prefer the left child over the right child.
			 */
			/* XXX - This is not always necessary (if the children
			   have tags which must be seen for every match of that
			   child). */
			/* XXX - Check if this is the only place where
			   tre_add_tag_right is used.	 If so, use
			   tre_add_tag_left (putting the tag before the child as
			   opposed after the child) and throw away
			   tre_add_tag_right. */
			if (node->num_submatches > 0) {
				if (!first_pass) {
					status = tre_add_tag_right(mem, left,
								   tag_left);
					tnfa->tag_directions[tag_left] =
					    TRE_TAG_MAXIMIZE;
					if (status == REG_OK)
						status = tre_add_tag_right(
						    mem, right, tag_right);
					tnfa->tag_directions[tag_right] =
					    TRE_TAG_MAXIMIZE;
				}
				num_tags += 2;
			}
			direction = TRE_TAG_MAXIMIZE;
			break;
		}

		default:
			assert(0);
			break;

		} /* end switch(symbol) */
	} /* end while(tre_stack_num_objects(stack) > bottom) */

	if (!first_pass)
		tre_purge_regset(regset, tnfa, tag);

	if (!first_pass && minimal_tag >= 0) {
		int i;
		for (i = 0; tnfa->minimal_tags[i] >= 0; i++)
			;
		tnfa->minimal_tags[i] = tag;
		tnfa->minimal_tags[i + 1] = minimal_tag;
		tnfa->minimal_tags[i + 2] = -1;
		minimal_tag = -1;
		num_minimals++;
	}

	/* The first tag is the start of the match: the leftmost one wins, also where a minimal repetition begins there. */
	if (!first_pass && num_tags > 0)
		tnfa->tag_directions[0] = TRE_TAG_MINIMIZE;

	assert(tree->num_tags == num_tags);
	tnfa->end_tag = num_tags;
	tnfa->num_tags = num_tags;
	tnfa->num_minimals = num_minimals;
	xfree(orig_regset);
	xfree(parents);
	xfree(saved_states);
	return status;
}

/*
 * The tags of the POSIX rule.
 *
 * XBD 9.1 asks that, inside the leftmost and longest match, each subpattern
 * from left to right takes the longest string it can, and that an empty
 * string counts as longer than no match.  Two paths that reach one state are
 * compared tag by tag in the order of the numbers, so the numbers follow the
 * tree from the top down and from the left to the right:
 *
 *  - Tag 0 is the start of the match; the smallest wins.
 *  - A boundary tag stands between two items of a catenation.  It is numbered
 *    before the tags inside either item, and the largest wins.
 *  - A branch tag stands before the left branch of an alternation.  It is
 *    unset on the other branch, so the left branch wins between two branches
 *    that end at the same place.
 *  - A round tag stands before the operand of a repetition.  It does not hold
 *    a position but a rank of the ends of all rounds so far (regexec.c keeps
 *    it), and the path whose first different round is longer wins.  A new
 *    round unsets the tags inside the operand, whose numbers follow its own.
 *
 * A subexpression starts at the last tag before it and ends at the first one
 * after it.  Where a branch or a round can leave it out, its start has a tag
 * of its own, which is then unset.
 */

/* No tag stands at the start of an item, and nothing inside the item asks for one. */
#define TAG_NONE (-2)

/* The end of the item is the end of the whole match, which needs no tag. */
#define TAG_END (-1)

/* How much a pattern without subexpressions can take. */
typedef enum {
	WIDTH_FIXED,	/* one length: a character, an assertion, or a fixed number of characters */
	WIDTH_SIMPLE,	/* a repetition of one character */
	WIDTH_OTHER	/* anything else */
} tre_width_t;

/* Tells how much a pattern without subexpressions can take. */
static tre_width_t
tre_node_width(tre_ast_node_t *node)
{
	tre_literal_t *lit;
	tre_union_t *uni;
	tre_iteration_t *iter;
	tre_width_t width;

	/* A bracket expression is an alternation of characters. */
	while (node->type == UNION) {
		uni = node->obj;
		width = tre_node_width(uni->right);
		if (width != WIDTH_FIXED)
			return WIDTH_OTHER;

		node = uni->left;
	}

	if (node->type == LITERAL) {
		lit = node->obj;
		if (IS_BACKREF(lit))
			return WIDTH_OTHER;

		return WIDTH_FIXED;
	}

	/* A repetition is simple when it repeats one character. */
	if (node->type == ITERATION) {
		iter = node->obj;
		if (iter->arg->type == ITERATION)
			return WIDTH_OTHER;

		width = tre_node_width(iter->arg);
		if (width != WIDTH_FIXED)
			return WIDTH_OTHER;
		if (iter->min == iter->max)
			return WIDTH_FIXED;

		return WIDTH_SIMPLE;
	}

	/* A collating element of several characters, for example. */
	return WIDTH_OTHER;
}

/* Tells whether a subexpression starts where the node starts, so that the start needs a tag. */
static int
tre_needs_start(tre_ast_node_t *node)
{
	tre_catenation_t *cat;

	/* Goes down the first items; repetitions and alternations tag their operands themselves. */
	while (node->submatch_id < 0) {
		if (node->type != CATENATION)
			return 0;

		cat = node->obj;
		node = cat->left;
	}

	return 1;
}

/*
 * Tells whether the boundary between two items of a catenation needs a tag;
 * loose says that the place of the start of left can vary since the last tag.
 */
static int
tre_needs_boundary(tre_ast_node_t *left, tre_ast_node_t *right, int loose)
{
	tre_catenation_t *cat;
	tre_width_t width;
	int needed;

	/* The end of a subexpression, or the start of one. */
	if (left->num_submatches > 0)
		return 1;
	needed = tre_needs_start(right);
	if (needed)
		return 1;

	/* Without variation there is nothing to choose. */
	if (!loose)
		return 0;

	/*
	 * In a run of repetitions of single characters, taking the most from
	 * left to right also takes the most in all, so one tag after the run is
	 * enough.
	 */
	width = tre_node_width(left);
	if (width == WIDTH_OTHER)
		return 1;
	if (right->type == CATENATION && right->submatch_id < 0) {
		cat = right->obj;
		right = cat->left;
	}
	if (right->num_submatches > 0)
		return 1;
	width = tre_node_width(right);

	return width == WIDTH_OTHER;
}

/* Puts a tag before *node and moves *node to what follows the tag.  Without mem it only counts the tag. */
static reg_errcode_t
tre_tag_before(tre_mem_t mem, tre_tnfa_t *tnfa, tre_ast_node_t **node, tre_tag_direction_t direction, int *tag)
{
	tre_ast_node_t *inner;
	reg_errcode_t status;

	*tag = tnfa->num_tags;
	tnfa->num_tags++;
	if (mem == NULL)
		return REG_OK;

	/* The node becomes the catenation of the tag and of what it was. */
	tnfa->tag_directions[*tag] = direction;
	status = tre_add_tag_left(mem, *node, *tag);
	if (status != REG_OK)
		return status;

	/* What follows the tag is still the marked item. */
	inner = ((tre_catenation_t *)(*node)->obj)->right;
	inner->submatch_id = (*node)->submatch_id;
	inner->num_submatches = (*node)->num_submatches;
	*node = inner;
	return REG_OK;
}

/*
 * Tags the items of node, which starts at the tag start and ends at the tag
 * end, and gives the subexpressions in it their tags.  Without mem it only
 * counts the tags; both passes make the same choices.
 */
static reg_errcode_t
tre_tag_node(tre_mem_t mem, tre_tnfa_t *tnfa, tre_ast_node_t *node, int start, int end)
{
	tre_catenation_t *cat;
	tre_union_t *uni;
	tre_iteration_t *iter;
	tre_ast_node_t *left, *right;
	tre_width_t width;
	tre_tag_direction_t direction;
	reg_errcode_t status;
	int inside, loose, needed, tag;

	/* Goes on with the right side of a catenation or an alternation, which can be a long chain. */
	loose = 0;
	for (;;) {
		/* Takes the start and the end of a subexpression. */
		inside = node->num_submatches;
		if (node->submatch_id >= 0) {
			inside--;
			if (mem != NULL) {
				tnfa->submatch_data[node->submatch_id].so_tag = start;
				tnfa->submatch_data[node->submatch_id].eo_tag = end;
			}
		}

		/* What has no subexpression inside has nothing to choose either. */
		if (inside == 0)
			return REG_OK;

		switch (node->type) {
		case CATENATION:
			cat = node->obj;
			left = cat->left;
			right = cat->right;
			width = tre_node_width(left);
			if (width != WIDTH_FIXED)
				loose = 1;

			/* Without a tag of its own, the boundary is not where a subexpression starts or ends. */
			tag = TAG_NONE;
			needed = tre_needs_boundary(left, right, loose);
			if (needed) {
				status = tre_tag_before(mem, tnfa, &right, TRE_TAG_MAXIMIZE, &tag);
				if (status != REG_OK)
					return status;

				loose = 0;
			}

			status = tre_tag_node(mem, tnfa, left, start, tag);
			if (status != REG_OK)
				return status;

			start = tag;
			node = right;
			break;
		case UNION:
			uni = node->obj;
			left = uni->left;
			right = uni->right;
			status = tre_tag_before(mem, tnfa, &left, TRE_TAG_MAXIMIZE, &tag);
			if (status != REG_OK)
				return status;
			status = tre_tag_node(mem, tnfa, left, tag, end);
			if (status != REG_OK)
				return status;

			/* The right branch needs a start of its own only for a subexpression. */
			start = TAG_NONE;
			needed = tre_needs_start(right);
			if (needed) {
				status = tre_tag_before(mem, tnfa, &right, TRE_TAG_MAXIMIZE, &start);
				if (status != REG_OK)
					return status;
			}

			loose = 0;
			node = right;
			break;
		case ITERATION:
			iter = node->obj;
			left = iter->arg;

			/* One round at most has no history. */
			tag = TAG_NONE;
			if (iter->max != 1) {
				status = tre_tag_before(mem, tnfa, &left, TRE_TAG_MAXIMIZE, &tag);
				if (status != REG_OK)
					return status;
			}

			start = TAG_NONE;
			needed = tre_needs_start(left);
			if (needed) {
				/*
				 * A question mark has no round tag that tells an
				 * empty round from no round, so its start does:
				 * set wins over unset.  With rounds the direction
				 * only matters where their history is not exact,
				 * with back references.
				 */
				direction = TRE_TAG_MINIMIZE;
				if (iter->max == 1)
					direction = TRE_TAG_MAXIMIZE;
				status = tre_tag_before(mem, tnfa, &left, direction, &start);
				if (status != REG_OK)
					return status;
			}

			status = tre_tag_node(mem, tnfa, left, start, end);
			if (status != REG_OK)
				return status;

			/* A new round unsets everything numbered inside the operand. */
			if (tag != TAG_NONE && mem != NULL) {
				tnfa->round_ends[tag] = tnfa->num_tags;
				tnfa->rounds[tnfa->num_rounds] = tag;
				tnfa->num_rounds++;
			}

			return REG_OK;
		default:
			assert(0);
			return REG_OK;
		}
	}
}

/* Tags the whole expression.  Without mem it only counts the tags. */
static reg_errcode_t
tre_tag_tree(tre_mem_t mem, tre_tnfa_t *tnfa, tre_ast_node_t *tree)
{
	reg_errcode_t status;
	unsigned int i;
	int start;

	tnfa->num_tags = 0;
	status = tre_tag_before(mem, tnfa, &tree, TRE_TAG_MINIMIZE, &start);
	if (status != REG_OK)
		return status;
	status = tre_tag_node(mem, tnfa, tree, start, TAG_END);
	if (status != REG_OK)
		return status;

	/* The end of the match is known by the number after the last tag. */
	tnfa->end_tag = tnfa->num_tags;
	if (mem != NULL) {
		for (i = 0; i < tnfa->num_submatches; i++) {
			if (tnfa->submatch_data[i].eo_tag == TAG_END)
				tnfa->submatch_data[i].eo_tag = tnfa->end_tag;
		}
	}

	return REG_OK;
}

/*
  AST to TNFA compilation routines.
*/

typedef enum { COPY_RECURSE, COPY_SET_RESULT_PTR } tre_copyast_symbol_t;

/* Flags for tre_copy_ast(). */
#define COPY_REMOVE_TAGS 1
#define COPY_MAXIMIZE_FIRST_TAG 2

/* Adds `count' to a number of positions or transitions, unless it grows too large. */
static reg_errcode_t
tre_add_count(int *total, int count)
{
	/* An expression of a few characters can ask for any number, as ((a{255}){255}){255} does. */
	if (count > COUNT_MAX - *total)
		return REG_ESPACE;

	*total += count;
	return REG_OK;
}

static reg_errcode_t
tre_copy_ast(tre_mem_t mem, tre_stack_t *stack, tre_ast_node_t *ast, int flags,
	     int *pos_add, tre_tag_direction_t *tag_directions,
	     tre_ast_node_t **copy, int *max_pos)
{
	reg_errcode_t status = REG_OK;
	int bottom = tre_stack_num_objects(stack);
	int low = -1, high = -1; /* The positions of the original. */
	int first_tag = 1;
	tre_ast_node_t **result = copy;
	tre_copyast_symbol_t symbol;

	STACK_PUSH(stack, voidptr, ast);
	STACK_PUSH(stack, int, COPY_RECURSE);

	while (status == REG_OK && tre_stack_num_objects(stack) > bottom) {
		tre_ast_node_t *node;
		if (status != REG_OK)
			break;

		symbol = (tre_copyast_symbol_t)tre_stack_pop_int(stack);
		switch (symbol) {
		case COPY_SET_RESULT_PTR:
			result = tre_stack_pop_voidptr(stack);
			break;
		case COPY_RECURSE:
			node = tre_stack_pop_voidptr(stack);
			switch (node->type) {
			case LITERAL: {
				tre_literal_t *lit = node->obj;
				int pos = lit->position;
				int min = lit->code_min;
				int max = lit->code_max;
				if (!IS_SPECIAL(lit) || IS_BACKREF(lit)) {
					if (low < 0 || pos < low)
						low = pos;
					if (pos > high)
						high = pos;
					status = tre_add_count(&pos, *pos_add);
					if (status != REG_OK)
						break;
				} else if (IS_TAG(lit) &&
					   (flags & COPY_REMOVE_TAGS)) {
					/* Change this tag to empty. */
					min = EMPTY;
					max = pos = -1;
				} else if (IS_TAG(lit) &&
					   (flags & COPY_MAXIMIZE_FIRST_TAG) &&
					   first_tag) {
					/* Maximize the first tag. */
					tag_directions[max] = TRE_TAG_MAXIMIZE;
					first_tag = 0;
				}
				*result =
				    tre_ast_new_literal(mem, min, max, pos);
				if (*result == NULL)
					status = REG_ESPACE;
				else {
					tre_literal_t *p = (*result)->obj;
					p->class = lit->class;
					p->neg_classes = lit->neg_classes;
				}

				if (pos > *max_pos)
					*max_pos = pos;
				break;
			}
			case UNION: {
				tre_union_t *uni = node->obj;
				tre_union_t *tmp;
				*result = tre_ast_new_union(mem, uni->left,
							    uni->right);
				if (*result == NULL) {
					status = REG_ESPACE;
					break;
				}
				tmp = (*result)->obj;
				result = &tmp->left;
				STACK_PUSHX(stack, voidptr, uni->right);
				STACK_PUSHX(stack, int, COPY_RECURSE);
				STACK_PUSHX(stack, voidptr, &tmp->right);
				STACK_PUSHX(stack, int, COPY_SET_RESULT_PTR);
				STACK_PUSHX(stack, voidptr, uni->left);
				STACK_PUSHX(stack, int, COPY_RECURSE);
				break;
			}
			case CATENATION: {
				tre_catenation_t *cat = node->obj;
				tre_catenation_t *tmp;
				*result = tre_ast_new_catenation(mem, cat->left,
								 cat->right);
				if (*result == NULL) {
					status = REG_ESPACE;
					break;
				}
				tmp = (*result)->obj;
				tmp->left = NULL;
				tmp->right = NULL;
				result = &tmp->left;

				STACK_PUSHX(stack, voidptr, cat->right);
				STACK_PUSHX(stack, int, COPY_RECURSE);
				STACK_PUSHX(stack, voidptr, &tmp->right);
				STACK_PUSHX(stack, int, COPY_SET_RESULT_PTR);
				STACK_PUSHX(stack, voidptr, cat->left);
				STACK_PUSHX(stack, int, COPY_RECURSE);
				break;
			}
			case ITERATION: {
				tre_iteration_t *iter = node->obj;
				STACK_PUSHX(stack, voidptr, iter->arg);
				STACK_PUSHX(stack, int, COPY_RECURSE);
				*result =
				    tre_ast_new_iter(mem, iter->arg, iter->min,
						     iter->max, iter->minimal);
				if (*result == NULL) {
					status = REG_ESPACE;
					break;
				}
				iter = (*result)->obj;
				result = &iter->arg;
				break;
			}
			default:
				assert(0);
				break;
			}
			break;
		}
	}

	/* The next copy starts after the last position of this one.  Counting
	   nodes instead is wrong where the original has unused positions, as
	   after a{0}. */
	if (status == REG_OK && high >= 0)
		status = tre_add_count(pos_add, high - low + 1);
	return status;
}

typedef enum { EXPAND_RECURSE, EXPAND_AFTER_ITER } tre_expand_ast_symbol_t;

/* Expands each iteration node that has a finite nonzero minimum or maximum
   iteration count to a catenated sequence of copies of the node. */
static reg_errcode_t
tre_expand_ast(tre_mem_t mem, tre_stack_t *stack, tre_ast_node_t *ast,
	       int *position, tre_tag_direction_t *tag_directions, int minimal)
{
	reg_errcode_t status = REG_OK;
	int bottom = tre_stack_num_objects(stack);
	int pos_add = 0;
	int max_pos = 0;

	STACK_PUSHR(stack, voidptr, ast);
	STACK_PUSHR(stack, int, EXPAND_RECURSE);
	while (status == REG_OK && tre_stack_num_objects(stack) > bottom) {
		tre_ast_node_t *node;
		tre_expand_ast_symbol_t symbol;

		if (status != REG_OK)
			break;

		symbol = (tre_expand_ast_symbol_t)tre_stack_pop_int(stack);
		node = tre_stack_pop_voidptr(stack);
		switch (symbol) {
		case EXPAND_RECURSE:
			switch (node->type) {
			case LITERAL: {
				tre_literal_t *lit = node->obj;
				if (!IS_SPECIAL(lit) || IS_BACKREF(lit)) {
					status = tre_add_count(&lit->position, pos_add);
					if (lit->position > max_pos)
						max_pos = lit->position;
				}
				break;
			}
			case UNION: {
				tre_union_t *uni = node->obj;
				STACK_PUSHX(stack, voidptr, uni->right);
				STACK_PUSHX(stack, int, EXPAND_RECURSE);
				STACK_PUSHX(stack, voidptr, uni->left);
				STACK_PUSHX(stack, int, EXPAND_RECURSE);
				break;
			}
			case CATENATION: {
				tre_catenation_t *cat = node->obj;
				STACK_PUSHX(stack, voidptr, cat->right);
				STACK_PUSHX(stack, int, EXPAND_RECURSE);
				STACK_PUSHX(stack, voidptr, cat->left);
				STACK_PUSHX(stack, int, EXPAND_RECURSE);
				break;
			}
			case ITERATION: {
				tre_iteration_t *iter = node->obj;
				STACK_PUSHX(stack, int, pos_add);
				STACK_PUSHX(stack, voidptr, node);
				STACK_PUSHX(stack, int, EXPAND_AFTER_ITER);
				STACK_PUSHX(stack, voidptr, iter->arg);
				STACK_PUSHX(stack, int, EXPAND_RECURSE);
				/* If we are going to expand this node at
				   EXPAND_AFTER_ITER then don't increase the
				   `pos' fields of the nodes now, it will get
				   done when expanding. */
				if (iter->min > 1 || iter->max > 1)
					pos_add = 0;
				break;
			}
			default:
				assert(0);
				break;
			}
			break;
		case EXPAND_AFTER_ITER: {
			tre_iteration_t *iter = node->obj;
			int pos_add_outer = tre_stack_pop_int(stack);

			/* An operand that is not copied has already moved with
			   what comes before it, and `pos_add' goes on to what
			   comes after it. */
			if (iter->min > 1 || iter->max > 1) {
				tre_ast_node_t *seq1 = NULL, *seq2 = NULL;
				int j;
				int pos_add_inside = pos_add;
				int pos_add_save;

				pos_add = pos_add_save = pos_add_outer;

				/* Create a catenated sequence of copies of the
				 * node. */
				for (j = 0; j < iter->min; j++) {
					tre_ast_node_t *copy;
					/* Each copy is a round and keeps its
					   tags.  With REG_MINIMAL remove tags
					   from all but the last copy. */
					int flags = 0;
					if (minimal)
						flags =
						    ((j + 1 < iter->min)
							 ? COPY_REMOVE_TAGS
							 : COPY_MAXIMIZE_FIRST_TAG);
					pos_add_save = pos_add;
					status = tre_copy_ast(
					    mem, stack, iter->arg, flags,
					    &pos_add, tag_directions, &copy,
					    &max_pos);
					if (status != REG_OK)
						return status;
					if (seq1 != NULL)
						seq1 = tre_ast_new_catenation(
						    mem, seq1, copy);
					else
						seq1 = copy;
					if (seq1 == NULL)
						return REG_ESPACE;
				}

				if (iter->max == -1) {
					/* No upper limit. */
					pos_add_save = pos_add;
					status = tre_copy_ast(
					    mem, stack, iter->arg, 0, &pos_add,
					    NULL, &seq2, &max_pos);
					if (status != REG_OK)
						return status;
					seq2 = tre_ast_new_iter(mem, seq2, 0,
								-1, 0);
					if (seq2 == NULL)
						return REG_ESPACE;
					if (!minimal) {
						/* The minimum is reached, so an
						   empty round is not wanted. */
						tre_ast_node_t *none;
						none = tre_ast_new_literal(
						    mem, EMPTY, -1, -1);
						if (none == NULL)
							return REG_ESPACE;
						seq2 = tre_ast_new_union(
						    mem, none, seq2);
						if (seq2 == NULL)
							return REG_ESPACE;
					}
				} else {
					for (j = iter->min; j < iter->max;
					     j++) {
						tre_ast_node_t *tmp, *copy;
						pos_add_save = pos_add;
						status = tre_copy_ast(
						    mem, stack, iter->arg, 0,
						    &pos_add, NULL, &copy,
						    &max_pos);
						if (status != REG_OK)
							return status;
						if (seq2 != NULL)
							seq2 =
							    tre_ast_new_catenation(
								mem, copy,
								seq2);
						else
							seq2 = copy;
						if (seq2 == NULL)
							return REG_ESPACE;
						if (!minimal && j + 1 == iter->max &&
						    iter->min == 0) {
							/* An empty first round is
							   preferred over none, as
							   in a repetition. */
							seq2 = tre_ast_new_iter(
							    mem, seq2, 0, 1, 0);
							if (seq2 == NULL)
								return REG_ESPACE;
							break;
						}
						tmp = tre_ast_new_literal(
						    mem, EMPTY, -1, -1);
						if (tmp == NULL)
							return REG_ESPACE;
						seq2 = tre_ast_new_union(
						    mem, tmp, seq2);
						if (seq2 == NULL)
							return REG_ESPACE;
					}
				}

				/* What comes after moves past the last copy,
				   and by what the operand has grown. */
				pos_add = pos_add_save;
				status = tre_add_count(&pos_add, pos_add_inside);
				if (status != REG_OK)
					return status;
				if (seq1 == NULL)
					seq1 = seq2;
				else if (seq2 != NULL)
					seq1 = tre_ast_new_catenation(mem, seq1,
								      seq2);
				if (seq1 == NULL)
					return REG_ESPACE;
				node->obj = seq1->obj;
				node->type = seq1->type;
			}

			break;
		}
		default:
			assert(0);
			break;
		}
	}

	if (status == REG_OK)
		status = tre_add_count(position, pos_add);

	/* `max_pos' should never be larger than `*position' if the above
	   code works, but just an extra safeguard let's make sure
	   `*position' is set large enough so enough memory will be
	   allocated for the transition table. */
	if (max_pos > *position)
		*position = max_pos;

	return status;
}

static tre_pos_and_tags_t *
tre_set_empty(tre_mem_t mem)
{
	tre_pos_and_tags_t *new_set;

	new_set = tre_mem_calloc(mem, sizeof(*new_set));
	if (new_set == NULL)
		return NULL;

	new_set[0].position = -1;
	new_set[0].code_min = -1;
	new_set[0].code_max = -1;

	return new_set;
}

static tre_pos_and_tags_t *
tre_set_one(tre_mem_t mem, int position, int code_min, int code_max,
	    tre_ctype_t class, tre_ctype_t *neg_classes, int backref)
{
	tre_pos_and_tags_t *new_set;

	new_set = tre_mem_calloc(mem, sizeof(*new_set) * 2);
	if (new_set == NULL)
		return NULL;

	new_set[0].position = position;
	new_set[0].code_min = code_min;
	new_set[0].code_max = code_max;
	new_set[0].class = class;
	new_set[0].neg_classes = neg_classes;
	new_set[0].backref = backref;
	new_set[1].position = -1;
	new_set[1].code_min = -1;
	new_set[1].code_max = -1;

	return new_set;
}

/*
 * Drops from a list of tags what does not change the effect of setting them
 * in order: all but the last of a tag that holds a position, all but the last
 * few of a round tag, which does not count further, and what a later start of
 * a round around it unsets.  The last is kept with back references, which can
 * be to the round before.  The list of a path through many empty copies of
 * an operand is then no longer than the tags, and a round that starts inside
 * another one of the list finds its tags unset (tre_set_tags() relies on it).
 */
static void
tre_trim_tags(const tre_tnfa_t *tnfa, int *tags)
{
	int *marks = tnfa->tag_marks;
	int count, last, out, base, tag, i;

	if (tags[0] < 0 || tags[1] < 0)
		return;

	/* For this list the mark of a tag is base and the number of times it
	   was kept, or base + ROUND_STARTS_MAX when no more is wanted.  The
	   base grows with every list, so that older marks are below it. */
	if (marks[tnfa->num_tags] > INT_MAX - 2 * (ROUND_STARTS_MAX + 1))
		memset(marks, 0, sizeof(*marks) * (tnfa->num_tags + 1));
	marks[tnfa->num_tags] += ROUND_STARTS_MAX + 1;
	base = marks[tnfa->num_tags];

	for (count = 0; tags[count] >= 0; count++)
		;

	/* Builds the new list at the end of the array, from its last tag on. */
	out = count;
	for (last = count - 1; last >= 0; last--) {
		tag = tags[last];
		if (marks[tag] >= base + ROUND_STARTS_MAX)
			continue;
		tags[--out] = tag;
		if (tnfa->round_ends[tag] == 0) {
			marks[tag] = base + ROUND_STARTS_MAX;
			continue;
		}
		if (marks[tag] > base) {
			marks[tag]++;
			continue;
		}
		marks[tag] = base + 1;

		if (tnfa->have_backrefs)
			continue;

		/* What is inside the round is not wanted before it.  The
		   inside of a marked round has its marks already. */
		i = tag + 1;
		while (i < tnfa->round_ends[tag]) {
			int next = i + 1;
			if (tnfa->round_ends[i] != 0 && marks[i] > base)
				next = tnfa->round_ends[i];
			marks[i] = base + ROUND_STARTS_MAX;
			i = next;
		}
	}

	/* Moves it to the front, with its end mark. */
	if (out > 0)
		memmove(tags, tags + out, sizeof(*tags) * (count - out + 1));
}

/* Tells whether an entry of the set is at the position and asks for nothing but what `assertions' ask for. */
static int
tre_position_covered(
	const tre_pos_and_tags_t *set,
	int count,
	int position,
	int assertions)
{
	int i;

	/* Looks for an entry at the position whose assertions are all among these. */
	for (i = 0; i < count; i++) {
		if (set[i].position == position &&
		    (set[i].assertions & ~assertions) == 0)
			return 1;
	}

	/* No entry covers these. */
	return 0;
}

/*
 * Makes the set of what set1 has after (tags_first) or before each of the
 * empty paths, and of what set2 has.  The paths come in the order they are
 * preferred, and so do the entries of one position.  An entry that an earlier
 * one at its position covers is left out: wherever it could be taken, so could
 * the earlier one, and that one wins.  Without this the entries of a position
 * double with every item that has two empty paths.
 */
static tre_pos_and_tags_t *
tre_set_union(tre_mem_t mem, const tre_tnfa_t *tnfa,
	      tre_pos_and_tags_t *set1, tre_pos_and_tags_t *set2,
	      const tre_empty_path_t *paths, int num_paths, int tags_first)
{
	int s1, s2, i, j, n, size1, covered;
	const tre_pos_and_tags_t *from;
	const tre_empty_path_t *path;
	tre_pos_and_tags_t *new_set;
	int *new_tags;
	int num_tags, assertions;
	unsigned long long room;

	/* Counts the entries of each set. */
	for (size1 = 0; set1[size1].position >= 0; size1++)
		;
	for (s2 = 0; set2[s2].position >= 0; s2++)
		;

	/* Allocates room for set1 once for each path, for set2 and for the end mark. */
	room = (unsigned long long)num_paths * size1 + s2 + 1;
	if (room > INT_MAX / sizeof(*new_set))
		return NULL;
	new_set = tre_mem_calloc(mem, sizeof(*new_set) * (size_t)room);
	if (!new_set)
		return NULL;

	/* Takes set1 once for each path. */
	s1 = 0;
	covered = 0;
	for (n = 0; n < num_paths * size1; n++) {
		path = &paths[n / size1];
		from = &set1[n % size1];
		assertions = path->assertions | from->assertions;

		/*
		 * The characters of one bracket expression stand together and
		 * are kept or left out as one, so only the first of them asks.
		 */
		if (n % size1 == 0 ||
		    from->position != from[-1].position ||
		    from->assertions != from[-1].assertions) {
			/* Looks for an earlier entry that covers this one, where one can. */
			covered = 0;
			if (assertions != 0 &&
			    (num_paths > 1 || path->assertions != 0))
				covered = tre_position_covered(new_set, s1, from->position, assertions);
		}
		if (covered)
			continue;

		/* The entry, with the assertions of the path. */
		new_set[s1] = *from;
		new_set[s1].assertions = assertions;

		/* Joins its tags with those of the path. */
		for (num_tags = 0; path->tags != NULL && path->tags[num_tags] >= 0; num_tags++)
			;
		if (from->tags == NULL && path->tags == NULL)
			new_set[s1].tags = NULL;
		else {
			for (i = 0;
			     from->tags != NULL && from->tags[i] >= 0;
			     i++)
				;
			new_tags = tre_mem_alloc(
			    mem, (sizeof(*new_tags) * (i + num_tags + 1)));
			if (new_tags == NULL)
				return NULL;
			/* The tags are set in the order of the array, and a
			   round tag unsets others, so the order is that of the
			   path. */
			new_set[s1].tags = new_tags;
			if (tags_first)
				for (j = 0; j < num_tags; j++)
					*new_tags++ = path->tags[j];
			for (j = 0; j < i; j++)
				*new_tags++ = from->tags[j];
			if (!tags_first)
				for (j = 0; j < num_tags; j++)
					*new_tags++ = path->tags[j];
			*new_tags = -1;
			tre_trim_tags(tnfa, new_set[s1].tags);
		}
		s1++;
	}

	/* Copies set2 as it is. */
	for (s2 = 0; set2[s2].position >= 0; s2++) {
		new_set[s1 + s2].position = set2[s2].position;
		new_set[s1 + s2].code_min = set2[s2].code_min;
		new_set[s1 + s2].code_max = set2[s2].code_max;
		/* XXX - why not | assertions here as well? */
		new_set[s1 + s2].assertions = set2[s2].assertions;
		new_set[s1 + s2].class = set2[s2].class;
		new_set[s1 + s2].neg_classes = set2[s2].neg_classes;
		new_set[s1 + s2].backref = set2[s2].backref;
		if (set2[s2].tags == NULL)
			new_set[s1 + s2].tags = NULL;
		else {
			for (i = 0; set2[s2].tags[i] >= 0; i++)
				;
			new_tags =
			    tre_mem_alloc(mem, sizeof(*new_tags) * (i + 1));
			if (new_tags == NULL)
				return NULL;
			for (j = 0; j < i; j++)
				new_tags[j] = set2[s2].tags[j];
			new_tags[j] = -1;
			new_set[s1 + s2].tags = new_tags;
		}
	}
	new_set[s1 + s2].position = -1;
	return new_set;
}

/*
 * Tells whether a path of the list asks for nothing but what `assertions'
 * ask for.  It can be taken wherever a later path with those assertions could
 * be, and it is preferred, so the later one is of no use.
 */
static int
tre_empty_path_covered(
	const tre_empty_path_t *paths,
	int count,
	int assertions)
{
	int i;

	/* Looks for a path whose assertions are all among these. */
	for (i = 0; i < count; i++) {
		if ((paths[i].assertions & ~assertions) == 0)
			return 1;
	}

	/* No path of the list covers these. */
	return 0;
}

/* Adds a path at the end of the list unless an earlier one covers it. */
static void
tre_add_empty_path(
	tre_empty_path_t *paths,
	int *count,
	int assertions,
	int *tags)
{
	int covered;

	/* Leaves out a path that an earlier one covers. */
	covered = tre_empty_path_covered(paths, *count, assertions);
	if (covered)
		return;

	paths[*count].assertions = assertions;
	paths[*count].tags = tags;
	(*count)++;
}

/*
 * Builds the list of the empty paths of a nullable node, in the order they are
 * preferred: a branch before those after it, and one round that takes nothing
 * before no round.  The nullable children have their lists already.  A list
 * of tags can be NULL, which sets nothing.
 */
static reg_errcode_t
tre_build_empty_paths(
	tre_mem_t mem,
	const tre_tnfa_t *tnfa,
	tre_ast_node_t *node)
{
	tre_empty_path_t found[TRE_EMPTY_PATHS_MAX];
	tre_empty_path_t *first;
	tre_empty_path_t *second;
	tre_ast_node_t *left;
	tre_ast_node_t *right;
	tre_literal_t *lit;
	tre_iteration_t *iter;
	int *tags;
	int count;
	int covered;
	int assertions;
	int length;
	int i;
	int j;
	int k;

	/* Lists the paths of the node from those of its children. */
	count = 0;
	switch (node->type) {
	case LITERAL:
		/* A tag, an assertion, or nothing at all. */
		lit = node->obj;
		tags = NULL;
		if (IS_TAG(lit)) {
			tags = tre_mem_alloc(mem, sizeof(*tags) * 2);
			if (tags == NULL)
				return REG_ESPACE;
			tags[0] = (int)lit->code_max;
			tags[1] = -1;
		}
		assertions = 0;
		if (IS_ASSERTION(lit))
			assertions = (int)lit->code_max;
		tre_add_empty_path(found, &count, assertions, tags);
		break;
	case UNION:
		/* The paths of the left branch come first, then those of the right one. */
		left = ((tre_union_t *)node->obj)->left;
		right = ((tre_union_t *)node->obj)->right;
		for (i = 0; left->nullable && i < left->num_empty_paths; i++)
			tre_add_empty_path(found, &count, left->empty_paths[i].assertions, left->empty_paths[i].tags);
		for (i = 0; right->nullable && i < right->num_empty_paths; i++)
			tre_add_empty_path(found, &count, right->empty_paths[i].assertions, right->empty_paths[i].tags);
		break;
	case CATENATION:
		/* Joins each path of the left side with each of the right one, the left side outermost. */
		left = ((tre_catenation_t *)node->obj)->left;
		right = ((tre_catenation_t *)node->obj)->right;
		for (i = 0; i < left->num_empty_paths; i++) {
			for (j = 0; j < right->num_empty_paths; j++) {
				first = &left->empty_paths[i];
				second = &right->empty_paths[j];
				assertions = first->assertions | second->assertions;
				covered = tre_empty_path_covered(found, count, assertions);
				if (covered)
					continue;

				/* The tags of the left side are set before those of the right one. */
				length = 0;
				for (k = 0; first->tags != NULL && first->tags[k] >= 0; k++)
					length++;
				for (k = 0; second->tags != NULL && second->tags[k] >= 0; k++)
					length++;
				tags = tre_mem_alloc(mem, sizeof(*tags) * (length + 1));
				if (tags == NULL)
					return REG_ESPACE;
				length = 0;
				for (k = 0; first->tags != NULL && first->tags[k] >= 0; k++)
					tags[length++] = first->tags[k];
				for (k = 0; second->tags != NULL && second->tags[k] >= 0; k++)
					tags[length++] = second->tags[k];
				tags[length] = -1;
				tre_trim_tags(tnfa, tags);

				tre_add_empty_path(found, &count, assertions, tags);
			}
		}

		break;
	case ITERATION:
		/* One round that takes nothing is preferred over no round. */
		iter = node->obj;
		left = iter->arg;
		for (i = 0; left->nullable && i < left->num_empty_paths; i++)
			tre_add_empty_path(found, &count, left->empty_paths[i].assertions, left->empty_paths[i].tags);
		if (iter->min == 0)
			tre_add_empty_path(found, &count, 0, NULL);
		break;
	default:
		assert(0);
		break;
	}

	/* Keeps the list with the node. */
	node->empty_paths = tre_mem_alloc(mem, sizeof(*found) * count);
	if (node->empty_paths == NULL)
		return REG_ESPACE;
	memcpy(node->empty_paths, found, sizeof(*found) * count);
	node->num_empty_paths = count;

	/* Succeeded: the node has its list. */
	return REG_OK;
}

typedef enum {
	NFL_RECURSE,
	NFL_POST_UNION,
	NFL_POST_CATENATION,
	NFL_POST_ITERATION
} tre_nfl_stack_symbol_t;

/* Computes and fills in the fields `nullable', `firstpos', and `lastpos' for
   the nodes of the AST `tree'. */
static reg_errcode_t
tre_compute_nfl(tre_mem_t mem, const tre_tnfa_t *tnfa, tre_stack_t *stack,
		tre_ast_node_t *tree)
{
	int bottom = tre_stack_num_objects(stack);
	tre_pos_and_tags_t *set;
	reg_errcode_t status;
	/* The one empty path of the sets of a union, which are joined as they are. */
	static const tre_empty_path_t none = {0, NULL};

	STACK_PUSHR(stack, voidptr, tree);
	STACK_PUSHR(stack, int, NFL_RECURSE);

	while (tre_stack_num_objects(stack) > bottom) {
		tre_nfl_stack_symbol_t symbol;
		tre_ast_node_t *node;

		symbol = (tre_nfl_stack_symbol_t)tre_stack_pop_int(stack);
		node = tre_stack_pop_voidptr(stack);
		switch (symbol) {
		case NFL_RECURSE:
			switch (node->type) {
			case LITERAL: {
				tre_literal_t *lit = (tre_literal_t *)node->obj;
				if (IS_BACKREF(lit)) {
					/* Back references: nullable = false,
					   firstpos = {i}, lastpos = {i}. */
					node->nullable = 0;
					node->firstpos = tre_set_one(
					    mem, lit->position, 0, TRE_CHAR_MAX,
					    0, NULL, -1);
					if (!node->firstpos)
						return REG_ESPACE;
					node->lastpos = tre_set_one(
					    mem, lit->position, 0, TRE_CHAR_MAX,
					    0, NULL, (int)lit->code_max);
					if (!node->lastpos)
						return REG_ESPACE;
				} else if (lit->code_min < 0) {
					/* Tags, empty strings, params, and zero
					   width assertions: nullable = true,
					   firstpos = {}, and lastpos = {}. */
					node->nullable = 1;
					node->firstpos = tre_set_empty(mem);
					if (!node->firstpos)
						return REG_ESPACE;
					node->lastpos = tre_set_empty(mem);
					if (!node->lastpos)
						return REG_ESPACE;
				} else {
					/* Literal at position i: nullable =
					   false, firstpos = {i}, lastpos = {i}.
					 */
					node->nullable = 0;
					node->firstpos = tre_set_one(
					    mem, lit->position,
					    (int)lit->code_min,
					    (int)lit->code_max, 0, NULL, -1);
					if (!node->firstpos)
						return REG_ESPACE;
					node->lastpos = tre_set_one(
					    mem, lit->position,
					    (int)lit->code_min,
					    (int)lit->code_max, lit->class,
					    lit->neg_classes, -1);
					if (!node->lastpos)
						return REG_ESPACE;
				}
				break;
			}

			case UNION:
				/* Compute the attributes for the two subtrees,
				   and after that for this node. */
				STACK_PUSHR(stack, voidptr, node);
				STACK_PUSHR(stack, int, NFL_POST_UNION);
				STACK_PUSHR(stack, voidptr,
					    ((tre_union_t *)node->obj)->right);
				STACK_PUSHR(stack, int, NFL_RECURSE);
				STACK_PUSHR(stack, voidptr,
					    ((tre_union_t *)node->obj)->left);
				STACK_PUSHR(stack, int, NFL_RECURSE);
				break;

			case CATENATION:
				/* Compute the attributes for the two subtrees,
				   and after that for this node. */
				STACK_PUSHR(stack, voidptr, node);
				STACK_PUSHR(stack, int, NFL_POST_CATENATION);
				STACK_PUSHR(
				    stack, voidptr,
				    ((tre_catenation_t *)node->obj)->right);
				STACK_PUSHR(stack, int, NFL_RECURSE);
				STACK_PUSHR(
				    stack, voidptr,
				    ((tre_catenation_t *)node->obj)->left);
				STACK_PUSHR(stack, int, NFL_RECURSE);
				break;

			case ITERATION:
				/* Compute the attributes for the subtree, and
				   after that for this node. */
				STACK_PUSHR(stack, voidptr, node);
				STACK_PUSHR(stack, int, NFL_POST_ITERATION);
				STACK_PUSHR(
				    stack, voidptr,
				    ((tre_iteration_t *)node->obj)->arg);
				STACK_PUSHR(stack, int, NFL_RECURSE);
				break;
			}
			break; /* end case: NFL_RECURSE */

		case NFL_POST_UNION: {
			tre_union_t *uni = (tre_union_t *)node->obj;
			node->nullable =
			    uni->left->nullable || uni->right->nullable;
			node->firstpos =
			    tre_set_union(mem, tnfa, uni->left->firstpos,
					  uni->right->firstpos, &none, 1, 0);
			if (!node->firstpos)
				return REG_ESPACE;
			node->lastpos =
			    tre_set_union(mem, tnfa, uni->left->lastpos,
					  uni->right->lastpos, &none, 1, 0);
			if (!node->lastpos)
				return REG_ESPACE;
			break;
		}

		case NFL_POST_ITERATION: {
			tre_iteration_t *iter = (tre_iteration_t *)node->obj;

			if (iter->min == 0 || iter->arg->nullable)
				node->nullable = 1;
			else
				node->nullable = 0;
			node->firstpos = iter->arg->firstpos;
			node->lastpos = iter->arg->lastpos;
			break;
		}

		case NFL_POST_CATENATION: {
			tre_catenation_t *cat = node->obj;
			node->nullable =
			    cat->left->nullable && cat->right->nullable;

			/* Compute firstpos. */
			if (cat->left->nullable) {
				/* The right side is also entered by each empty path of the left one, after the left side. */
				set = tre_set_union(mem, tnfa, cat->right->firstpos, cat->left->firstpos,
						    cat->left->empty_paths, cat->left->num_empty_paths, 1);
				if (!set)
					return REG_ESPACE;
				node->firstpos = set;
			} else {
				node->firstpos = cat->left->firstpos;
			}

			/* Compute lastpos. */
			if (cat->right->nullable) {
				/* The left side is also left by each empty path of the right one, after the right side. */
				set = tre_set_union(mem, tnfa, cat->left->lastpos, cat->right->lastpos,
						    cat->right->empty_paths, cat->right->num_empty_paths, 0);
				if (!set)
					return REG_ESPACE;
				node->lastpos = set;
			} else {
				node->lastpos = cat->right->lastpos;
			}
			break;
		}

		default:
			assert(0);
			break;
		}

		/* The node is complete once it knows whether it is nullable. */
		if (node->nullable == 1) {
			status = tre_build_empty_paths(mem, tnfa, node);
			if (status != REG_OK)
				return status;
		}
	}

	return REG_OK;
}

/*
 * Adds a transition from each position in `p1' to each position in `p2'.
 * Without `transitions' it only adds to `counts' how many can leave each
 * position; with them `counts' tells how many each position has so far.
 */
static reg_errcode_t
tre_make_trans(const tre_tnfa_t *tnfa, tre_pos_and_tags_t *p1,
	       tre_pos_and_tags_t *p2,
	       tre_tnfa_transition_t *transitions, int *counts, int *offs)
{
	tre_pos_and_tags_t *orig_p2 = p2;
	tre_tnfa_transition_t *trans;
	int i, j, l, p2_entries, prev_p2_pos, prev_p2_assertions;

	if (transitions != NULL)
		while (p1->position >= 0) {
			p2 = orig_p2;
			prev_p2_pos = -1;
			prev_p2_assertions = 0;
			while (p2->position >= 0) {
				/* The characters of one bracket expression stand
				   together, with the same assertions and tags:
				   one is enough.  Another empty path to this
				   position has other assertions. */
				if (p2->position == prev_p2_pos &&
				    p2->assertions == prev_p2_assertions) {
					p2++;
					continue;
				}
				prev_p2_pos = p2->position;
				prev_p2_assertions = p2->assertions;
				/* Set `trans' to point to the next unused
				   transition from position `p1->position'. */
				trans = transitions + offs[p1->position] + counts[p1->position];
				counts[p1->position]++;

				(trans + 1)->state = NULL;
				/* Use the character ranges, assertions, etc.
				   from `p1' for the transition from `p1' to
				   `p2'. */
				trans->code_min = p1->code_min;
				trans->code_max = p1->code_max;
				trans->state = transitions + offs[p2->position];
				trans->state_id = p2->position;
				trans->assertions =
				    p1->assertions | p2->assertions |
				    (p1->class ? ASSERT_CHAR_CLASS : 0) |
				    (p1->neg_classes != NULL
					 ? ASSERT_CHAR_CLASS_NEG
					 : 0);
				if (p1->backref >= 0) {
					assert((trans->assertions &
						ASSERT_CHAR_CLASS) == 0);
					assert(p2->backref < 0);
					trans->u.backref = p1->backref;
					trans->assertions |= ASSERT_BACKREF;
				} else
					trans->u.class = p1->class;
				if (p1->neg_classes != NULL) {
					for (i = 0; p1->neg_classes[i] !=
						    (tre_ctype_t)0;
					     i++)
						;
					trans->neg_classes = xmalloc(
					    sizeof(*trans->neg_classes) *
					    (i + 1));
					if (trans->neg_classes == NULL)
						return REG_ESPACE;
					for (i = 0; p1->neg_classes[i] !=
						    (tre_ctype_t)0;
					     i++)
						trans->neg_classes[i] =
						    p1->neg_classes[i];
					trans->neg_classes[i] = (tre_ctype_t)0;
				} else
					trans->neg_classes = NULL;

				/* Find out how many tags this transition has.
				 */
				i = 0;
				if (p1->tags != NULL)
					while (p1->tags[i] >= 0)
						i++;
				j = 0;
				if (p2->tags != NULL)
					while (p2->tags[j] >= 0)
						j++;

				/* If we are overwriting a transition, free the
				 * old tag array. */
				if (trans->tags != NULL)
					xfree(trans->tags);
				trans->tags = NULL;

				/* If there were any tags, allocate an array and
				 * fill it. */
				if (i + j > 0) {
					trans->tags = xmalloc(
					    sizeof(*trans->tags) * (i + j + 1));
					if (!trans->tags)
						return REG_ESPACE;
					i = 0;
					if (p1->tags != NULL)
						while (p1->tags[i] >= 0) {
							trans->tags[i] =
							    p1->tags[i];
							i++;
						}
					l = i;
					j = 0;
					if (p2->tags != NULL)
						while (p2->tags[j] >= 0) {
							trans->tags[l++] =
							    p2->tags[j];
							j++;
						}
					trans->tags[l] = -1;
					tre_trim_tags(tnfa, trans->tags);
				}

				p2++;
			}
			p1++;
		}
	else {
		/* Compute a maximum limit for the number of transitions leaving
		   from each state. */
		for (p2_entries = 0; p2[p2_entries].position >= 0; p2_entries++)
			;
		for (; p1->position >= 0; p1++)
			if (tre_add_count(&counts[p1->position], p2_entries) != REG_OK)
				return REG_ESPACE;
	}
	return REG_OK;
}

/* Converts the syntax tree to a TNFA.	All the transitions in the TNFA are
   labelled with one character range (there are no transitions on empty
   strings).  The TNFA takes O(n^2) space in the worst case, `n' is size of
   the regexp. */
static reg_errcode_t
tre_ast_to_tnfa(const tre_tnfa_t *tnfa, tre_ast_node_t *node,
		tre_tnfa_transition_t *transitions,
		int *counts, int *offs)
{
	tre_union_t *uni;
	tre_catenation_t *cat;
	tre_iteration_t *iter;
	reg_errcode_t errcode = REG_OK;

	/* XXX - recurse using a stack!. */
	switch (node->type) {
	case LITERAL:
		break;
	case UNION:
		uni = (tre_union_t *)node->obj;
		errcode = tre_ast_to_tnfa(tnfa, uni->left, transitions, counts, offs);
		if (errcode != REG_OK)
			return errcode;
		errcode =
		    tre_ast_to_tnfa(tnfa, uni->right, transitions, counts, offs);
		break;

	case CATENATION:
		cat = (tre_catenation_t *)node->obj;
		/* Add a transition from each position in cat->left->lastpos
		   to each position in cat->right->firstpos. */
		errcode =
		    tre_make_trans(tnfa, cat->left->lastpos, cat->right->firstpos,
				   transitions, counts, offs);
		if (errcode != REG_OK)
			return errcode;
		errcode = tre_ast_to_tnfa(tnfa, cat->left, transitions, counts, offs);
		if (errcode != REG_OK)
			return errcode;
		errcode =
		    tre_ast_to_tnfa(tnfa, cat->right, transitions, counts, offs);
		break;

	case ITERATION:
		iter = (tre_iteration_t *)node->obj;
		assert(iter->max == -1 || iter->max == 1);

		if (iter->max == -1) {
			assert(iter->min == 0 || iter->min == 1);
			/* Add a transition from each last position in the
			   iterated expression to each first position. */
			errcode = tre_make_trans(tnfa, iter->arg->lastpos,
						 iter->arg->firstpos,
						 transitions, counts, offs);
			if (errcode != REG_OK)
				return errcode;
		}
		errcode = tre_ast_to_tnfa(tnfa, iter->arg, transitions, counts, offs);
		break;
	}
	return errcode;
}

#define ERROR_EXIT(err)                                                        \
	do {                                                                   \
		errcode = err;                                                 \
		if (/*CONSTCOND*/ 1)                                           \
			goto error_exit;                                       \
	} while (/*CONSTCOND*/ 0)

int
regcomp(regex_t *restrict preg, const char *restrict regex, int cflags)
{
	tre_stack_t *stack;
	tre_ast_node_t *tree, *tmp_ast_l, *tmp_ast_r;
	tre_pos_and_tags_t *p;
	int *counts = NULL, *offs = NULL;
	int i, add = 0;
	tre_tnfa_transition_t *transitions, *initial;
	tre_tnfa_t *tnfa = NULL;
	tre_submatch_data_t *submatch_data;
	tre_tag_direction_t *tag_directions = NULL;
	reg_errcode_t errcode;
	tre_mem_t mem;

	/* Parse context. */
	tre_parse_ctx_t parse_ctx;

	/* Allocate a stack used throughout the compilation process for various
	   purposes. */
	stack = tre_stack_new(512, 1024000, 128);
	if (!stack)
		return REG_ESPACE;
	/* Allocate a fast memory allocator. */
	mem = tre_mem_new();
	if (!mem) {
		tre_stack_destroy(stack);
		return REG_ESPACE;
	}

	/* Parse the regexp. */
	memset(&parse_ctx, 0, sizeof(parse_ctx));
	parse_ctx.mem = mem;
	parse_ctx.stack = stack;
	parse_ctx.start = regex;
	parse_ctx.cflags = cflags;
	parse_ctx.max_backref = -1;
	errcode = tre_parse(&parse_ctx);
	if (errcode != REG_OK)
		ERROR_EXIT(errcode);
	preg->re_nsub = parse_ctx.submatch_id - 1;
	tree = parse_ctx.n;

#ifdef TRE_DEBUG
	tre_ast_print(tree);
#endif /* TRE_DEBUG */

	/* Referring to nonexistent subexpressions is illegal. */
	if (parse_ctx.max_backref > (int)preg->re_nsub)
		ERROR_EXIT(REG_ESUBREG);

	/* Allocate the TNFA struct. */
	tnfa = xcalloc(1, sizeof(tre_tnfa_t));
	if (tnfa == NULL)
		ERROR_EXIT(REG_ESPACE);
	tnfa->have_backrefs = parse_ctx.max_backref >= 0;
	tnfa->have_approx = 0;
	tnfa->num_submatches = parse_ctx.submatch_id;

	/* Set up tags for submatch addressing.  If REG_NOSUB is set and the
	   regexp does not have back references, this can be skipped. */
	if (tnfa->have_backrefs || !(cflags & REG_NOSUB)) {

		/* REG_MINIMAL has a way of its own to choose; the POSIX rule
		   first puts the items in the order the tags are compared in. */
		if (cflags & REG_MINIMAL) {
			errcode = tre_add_tags(NULL, stack, tree, tnfa);
		} else {
			errcode = tre_lean_right(stack, tree);
			if (errcode != REG_OK)
				ERROR_EXIT(errcode);
			errcode = tre_tag_tree(NULL, tnfa, tree);
		}
		if (errcode != REG_OK)
			ERROR_EXIT(errcode);

		if (tnfa->num_tags > 0) {
			tag_directions = xmalloc(sizeof(*tag_directions) *
						 (tnfa->num_tags + 1));
			if (tag_directions == NULL)
				ERROR_EXIT(REG_ESPACE);
			tnfa->tag_directions = tag_directions;
			memset(tag_directions, -1,
			       sizeof(*tag_directions) * (tnfa->num_tags + 1));
		}
		tnfa->minimal_tags = xcalloc((unsigned)tnfa->num_tags * 2 + 1,
					     sizeof(*tnfa->minimal_tags));
		if (tnfa->minimal_tags == NULL)
			ERROR_EXIT(REG_ESPACE);
		tnfa->minimal_tags[0] = -1;

		/* The round tags, for each tag the end of the tags inside its rounds (0 for any other tag), and the marks for tre_trim_tags(). */
		tnfa->round_ends = xcalloc((unsigned)tnfa->num_tags * 3 + 1,
					   sizeof(*tnfa->round_ends));
		if (tnfa->round_ends == NULL)
			ERROR_EXIT(REG_ESPACE);
		tnfa->rounds = tnfa->round_ends + tnfa->num_tags;
		tnfa->tag_marks = tnfa->rounds + tnfa->num_tags;

		/* A subexpression that no path can take, as in (a){0}, has no tags. */
		submatch_data = xcalloc((unsigned)parse_ctx.submatch_id,
					sizeof(*submatch_data));
		if (submatch_data == NULL)
			ERROR_EXIT(REG_ESPACE);
		for (i = 0; i < parse_ctx.submatch_id; i++)
			submatch_data[i].so_tag = submatch_data[i].eo_tag = -1;
		tnfa->submatch_data = submatch_data;

		if (cflags & REG_MINIMAL)
			errcode = tre_add_tags(mem, stack, tree, tnfa);
		else
			errcode = tre_tag_tree(mem, tnfa, tree);
		if (errcode != REG_OK)
			ERROR_EXIT(errcode);
	}

	/* Expand iteration nodes. */
	errcode = tre_expand_ast(mem, stack, tree, &parse_ctx.position,
				 tag_directions,
				 (cflags & REG_MINIMAL) != 0);
	if (errcode != REG_OK)
		ERROR_EXIT(errcode);

	/* Add a dummy node for the final state.
	   XXX - For certain patterns this dummy node can be optimized away,
		 for example "a*" or "ab*".	Figure out a simple way to
	   detect this possibility. */
	tmp_ast_l = tree;
	tmp_ast_r = tre_ast_new_literal(mem, 0, 0, parse_ctx.position++);
	if (tmp_ast_r == NULL)
		ERROR_EXIT(REG_ESPACE);

	tree = tre_ast_new_catenation(mem, tmp_ast_l, tmp_ast_r);
	if (tree == NULL)
		ERROR_EXIT(REG_ESPACE);

	errcode = tre_compute_nfl(mem, tnfa, stack, tree);
	if (errcode != REG_OK)
		ERROR_EXIT(errcode);

	counts = xcalloc(parse_ctx.position, sizeof(*counts));
	if (counts == NULL)
		ERROR_EXIT(REG_ESPACE);

	offs = xcalloc(parse_ctx.position, sizeof(*offs));
	if (offs == NULL)
		ERROR_EXIT(REG_ESPACE);

	errcode = tre_ast_to_tnfa(tnfa, tree, NULL, counts, NULL);
	if (errcode != REG_OK)
		ERROR_EXIT(errcode);

	add = 0;
	for (i = 0; i < parse_ctx.position; i++) {
		offs[i] = add;
		errcode = tre_add_count(&add, counts[i] + 1);
		if (errcode != REG_OK)
			ERROR_EXIT(errcode);
		counts[i] = 0;
	}
	transitions = xcalloc((unsigned)add + 1, sizeof(*transitions));
	if (transitions == NULL)
		ERROR_EXIT(REG_ESPACE);
	tnfa->transitions = transitions;
	tnfa->num_transitions = add;

	errcode = tre_ast_to_tnfa(tnfa, tree, transitions, counts, offs);
	if (errcode != REG_OK)
		ERROR_EXIT(errcode);

	tnfa->firstpos_chars = NULL;

	p = tree->firstpos;
	i = 0;
	while (p->position >= 0) {
		i++;
		p++;
	}

	initial = xcalloc((unsigned)i + 1, sizeof(tre_tnfa_transition_t));
	if (initial == NULL)
		ERROR_EXIT(REG_ESPACE);
	tnfa->initial = initial;

	i = 0;
	for (p = tree->firstpos; p->position >= 0; p++) {
		initial[i].state = transitions + offs[p->position];
		initial[i].state_id = p->position;
		initial[i].tags = NULL;
		/* Copy the arrays p->tags, and p->params, they are allocated
		   from a tre_mem object. */
		if (p->tags) {
			int j;
			for (j = 0; p->tags[j] >= 0; j++)
				;
			initial[i].tags = xmalloc(sizeof(*p->tags) * (j + 1));
			if (!initial[i].tags)
				ERROR_EXIT(REG_ESPACE);
			memcpy(initial[i].tags, p->tags,
			       sizeof(*p->tags) * (j + 1));
		}
		initial[i].assertions = p->assertions;
		i++;
	}
	initial[i].state = NULL;

	tnfa->num_transitions = add;
	tnfa->final = transitions + offs[tree->lastpos[0].position];
	tnfa->num_states = parse_ctx.position;
	tnfa->cflags = cflags;

	tre_mem_destroy(mem);
	tre_stack_destroy(stack);
	xfree(counts);
	xfree(offs);

	preg->TRE_REGEX_T_FIELD = (void *)tnfa;
	return REG_OK;

error_exit:
	/* Free everything that was allocated and return the error code. */
	tre_mem_destroy(mem);
	if (stack != NULL)
		tre_stack_destroy(stack);
	if (counts != NULL)
		xfree(counts);
	if (offs != NULL)
		xfree(offs);
	preg->TRE_REGEX_T_FIELD = (void *)tnfa;
	regfree(preg);
	return errcode;
}

void
regfree(regex_t *preg)
{
	tre_tnfa_t *tnfa;
	unsigned int i;
	tre_tnfa_transition_t *trans;

	tnfa = (void *)preg->TRE_REGEX_T_FIELD;
	if (!tnfa)
		return;

	for (i = 0; i < tnfa->num_transitions; i++)
		if (tnfa->transitions[i].state) {
			if (tnfa->transitions[i].tags)
				xfree(tnfa->transitions[i].tags);
			if (tnfa->transitions[i].neg_classes)
				xfree(tnfa->transitions[i].neg_classes);
		}
	if (tnfa->transitions)
		xfree(tnfa->transitions);

	if (tnfa->initial) {
		for (trans = tnfa->initial; trans->state; trans++) {
			if (trans->tags)
				xfree(trans->tags);
		}
		xfree(tnfa->initial);
	}

	if (tnfa->submatch_data) {
		for (i = 0; i < tnfa->num_submatches; i++)
			if (tnfa->submatch_data[i].parents)
				xfree(tnfa->submatch_data[i].parents);
		xfree(tnfa->submatch_data);
	}

	if (tnfa->tag_directions)
		xfree(tnfa->tag_directions);
	if (tnfa->firstpos_chars)
		xfree(tnfa->firstpos_chars);
	if (tnfa->minimal_tags)
		xfree(tnfa->minimal_tags);
	if (tnfa->round_ends)
		xfree(tnfa->round_ends);
	xfree(tnfa);
	preg->TRE_REGEX_T_FIELD = NULL;
}
