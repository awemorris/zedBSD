/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The linker script of the linker: the tree the reader makes of a script
 * file, and the reader's entry points.
 *
 * A script is a list of statements in the order they are written: symbol
 * assignments, ASSERTs and, inside SECTIONS, descriptions of output
 * sections.  An output section holds statements of its own, among them the
 * input descriptions that name which input sections go into it.  PHDRS
 * gives the program headers, ENTRY the entry symbol.  The reader checks the
 * syntax, the constructs the linker does not take, the section and segment
 * names, and the target the script names; it evaluates nothing.
 *
 * Everything the reader makes is in the arena given to it, except the items
 * of the arrays (struct zc_vec), which lk_script_free releases.
 *
 * Format referenced: the GNU ld manual, "Linker Scripts".
 */

#ifndef ZCC_LD_LD_SCRIPT_H
#define ZCC_LD_LD_SCRIPT_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"

struct lk_ctx;
struct lk_input_section;
struct lk_output_section;
struct lk_script_output;

/*
 * The most that an expression can nest: parentheses, unary operators,
 * conditional branches, and the height of the tree a chain of operators
 * makes.  It keeps the reader and the evaluator within the stack.
 */
#define LK_SCRIPT_NESTING_MAX	200U

/*
 * What one node of an expression is.
 */
enum lk_expr_kind {
	LK_EXPR_NUMBER,
	LK_EXPR_DOT,		/* the location counter */
	LK_EXPR_SYMBOL,
	LK_EXPR_UNARY,		/* op applied to a */
	LK_EXPR_BINARY,		/* a op b */
	LK_EXPR_CONDITIONAL,	/* a ? b : c */
	LK_EXPR_ADDR,		/* name is a section */
	LK_EXPR_LOADADDR,	/* name is a section */
	LK_EXPR_SIZEOF,		/* name is a section */
	LK_EXPR_ALIGNOF,	/* name is a section */
	LK_EXPR_SIZEOF_HEADERS,
	LK_EXPR_ALIGN,		/* a aligned to b; the one-argument form has the location counter as a */
	LK_EXPR_ABSOLUTE,	/* a */
	LK_EXPR_MAX,		/* a, b */
	LK_EXPR_MIN		/* a, b */
};

/*
 * The operator of a unary or binary node.
 */
enum lk_operator {
	LK_OP_NONE,
	LK_OP_NEGATE,		/* unary - */
	LK_OP_COMPLEMENT,	/* unary ~ */
	LK_OP_NOT,		/* unary ! */
	LK_OP_PLUS,		/* unary + */
	LK_OP_LOGICAL_OR,
	LK_OP_LOGICAL_AND,
	LK_OP_OR,
	LK_OP_XOR,
	LK_OP_AND,
	LK_OP_EQUAL,
	LK_OP_NOT_EQUAL,
	LK_OP_LESS,
	LK_OP_LESS_EQUAL,
	LK_OP_GREATER,
	LK_OP_GREATER_EQUAL,
	LK_OP_SHIFT_LEFT,
	LK_OP_SHIFT_RIGHT,
	LK_OP_ADD,
	LK_OP_SUBTRACT,
	LK_OP_MULTIPLY,
	LK_OP_DIVIDE,
	LK_OP_REMAINDER
};

/*
 * One node of an expression tree, in the script's arena.
 */
struct lk_expr {
	enum lk_expr_kind kind;
	int op;				/* enum lk_operator of UNARY and BINARY */
	uint64_t number;		/* NUMBER */
	const char *name;		/* SYMBOL, and the section of ADDR, LOADADDR, SIZEOF and ALIGNOF */
	struct lk_expr *a, *b, *c;
	unsigned long line;		/* 1-based line of the node's first token */
	unsigned height;		/* nodes on the longest path to a leaf, this one included */
};

/*
 * What one statement of a script is.
 */
enum lk_statement_kind {
	LK_STATEMENT_ASSIGN,	/* name = value */
	LK_STATEMENT_ASSERT,	/* value must not be 0 */
	LK_STATEMENT_INPUT,	/* an input section description */
	LK_STATEMENT_OUTPUT,	/* an output section description */
	LK_STATEMENT_ORPHAN	/* an output section the linker adds for input sections no description takes */
};

/*
 * One section name pattern of an input description, with the file patterns
 * that the EXCLUDE_FILE right before it left out.  An EXCLUDE_FILE counts
 * for one pattern only.
 */
struct lk_pattern {
	const char *section;
	const char **excluded;		/* NULL when excluded_count is 0 */
	size_t excluded_count;
};

/*
 * One statement of the script, in its arena.  The fields used depend on the
 * kind.
 */
struct lk_statement {
	enum lk_statement_kind kind;
	unsigned long line;		/* 1-based line of its first token */

	/* ASSIGN ("." is the location counter) and ASSERT. */
	const char *name;
	int provide;			/* PROVIDE or PROVIDE_HIDDEN */
	int hidden;			/* HIDDEN or PROVIDE_HIDDEN */
	int inactive;			/* ASSIGN: a PROVIDE that lost, which the layout does not evaluate */
	struct lk_expr *value;		/* ASSIGN: the whole right side, "x op= y" as "x op y"; ASSERT: the condition */
	const char *message;		/* ASSERT */

	/* INPUT. */
	const char *file_pattern;
	struct zc_vec patterns;		/* struct lk_pattern */
	int keep;			/* inside KEEP */
	struct zc_vec members;		/* struct lk_input_section *; the reader leaves it empty */

	/* OUTPUT and ORPHAN. */
	struct lk_script_output *output;
};

/*
 * One output section description.
 */
struct lk_script_output {
	const char *name;
	struct lk_expr *address;	/* NULL when the script gives none; so are at, align and subalign */
	struct lk_expr *at;		/* AT(), the load address */
	struct lk_expr *align;		/* ALIGN() */
	struct lk_expr *subalign;	/* SUBALIGN() */
	int noload;			/* (NOLOAD) */
	int discard;			/* /DISCARD/ */
	const char *segment;		/* the :segment written, or NULL (the layout then takes the previous section's) */
	struct zc_vec statements;	/* struct lk_statement *, in the order written */
	struct lk_output_section *section;	/* set by the layout */
	uint64_t load_address;		/* set by the layout */
	size_t segment_index;		/* set by the layout: its program header, or LK_NO_SEGMENT */
};

/* The segment_index of an output section that no program header holds. */
#define LK_NO_SEGMENT	((size_t)-1)

/*
 * One program header of PHDRS.
 */
struct lk_script_segment {
	const char *name;
	uint32_t type;			/* ZC_PT_LOAD */
	struct lk_expr *flags;		/* FLAGS(), or NULL */
};

/*
 * One script as read.
 */
struct lk_script {
	const char *path;
	const char *entry;		/* ENTRY(), or NULL; the last one written wins */
	int has_phdrs;			/* PHDRS was written */
	struct zc_vec segments;		/* struct lk_script_segment, in the order of PHDRS */
	struct zc_vec statements;	/* struct lk_statement *, in the order written, the ones outside SECTIONS among them */
	struct zc_vec assigned_names;	/* const char *, each name the script assigns ("." excluded), once */
	struct zc_vec referenced_names;	/* const char *, each symbol an expression names, once */
};

/*
 * A value of an expression: the number is always an absolute address, and
 * section only marks what it is relative to.
 */
struct lk_script_value {
	uint64_t number;
	struct lk_output_section *section;
};

/*
 * Reads a linker script from text (length bytes, no NUL needed).
 *
 * path names the script in the messages.  target is the link's target, which
 * OUTPUT_FORMAT and OUTPUT_ARCH must name; with NULL they are not checked.
 * The first error is reported through diag as "path:line: ..." and ends the
 * reading.  Returns the script, or NULL after an error.
 */
struct lk_script *lk_script_read(struct zc_arena *arena, const char *path, const char *text, size_t length, const struct zc_target *target, struct zc_diag *diag);

/*
 * Reads the linker script of the file at path, as lk_script_read does; a file
 * that cannot be read is reported as "path: cannot read: ...".
 */
struct lk_script *lk_script_load(struct zc_arena *arena, const char *path, const struct zc_target *target, struct zc_diag *diag);

/*
 * Releases the arrays of a script (not NULL); the arena still holds the rest.
 */
void lk_script_free(struct lk_script *script);

/*
 * Makes the symbols the script assigns, before the common symbols are
 * placed.  A plain assignment wins over the inputs' definitions; PROVIDE
 * makes its name only when it is referenced and nothing defines it, and is
 * marked inactive otherwise.  Returns 0.
 */
int lk_script_define_symbols(struct lk_ctx *ctx);

/*
 * Puts every input section into the output section the script names for it,
 * or into an orphan section of the same name, and makes the output sections
 * in the order the layout gives them.  Returns 0, or -1 after diagnostics.
 */
int lk_script_assign_sections(struct lk_ctx *ctx);

/*
 * After the scan: gives the script's global offset table its size, or takes
 * it out when nothing needs it.  Returns 0, or -1 after a diagnostic.
 */
int lk_script_settle_got(struct lk_ctx *ctx);

/*
 * Tells whether a statement is an output section that the output can have, an
 * orphan or a description other than /DISCARD/: 1 or 0.
 */
int lk_script_is_section(const struct lk_statement *statement);

/*
 * Tells whether an input description matches an input section, whether or
 * not an earlier description took it: 1 or 0.  lk_script_assign_sections has
 * begun.
 */
int lk_script_matches(const struct lk_ctx *ctx, const struct lk_statement *statement, const struct lk_input_section *input);

/*
 * Lays the output out as the script says: the addresses and load addresses of
 * the output sections, the program headers, the file offsets, every symbol's
 * address and the entry, checking the ASSERTs and the limits of the output.
 * Returns 0, or -1 after diagnostics.
 */
int lk_script_layout(struct lk_ctx *ctx);

#endif
