/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the two parts of the boot loader's Forth share between themselves:
 * ok-forth.c reads lines and compiles, ok-forth-run.c runs the cells of the
 * code.  Nothing else includes it.
 *
 * The code is a row of cells.  An instruction is one cell with its kind and
 * up to three cells with its operands.
 */

#ifndef KERN_BOOTLOADER_COMMON_OK_FORTH_INTERNAL_H
#define KERN_BOOTLOADER_COMMON_OK_FORTH_INTERNAL_H

#include "bootloader/common/ok-forth.h"

/* The bits of a built-in word: one that acts while it is read, and one that only a definition has. */
#define OK_BUILTIN_READ		1U
#define OK_BUILTIN_DEFINITION	2U

/*
 * The kind of a cell of code.
 *
 * The kinds of the built-in words that run come first, in the order of their
 * rows of the table of words; the kinds after OK_CELL_NUMBER have operands
 * and no name.  OK_CELL_EXIT is both a word and the end of a definition.
 */
enum ok_forth_cell {
	OK_CELL_DUP = 0,
	OK_CELL_QUESTION_DUP,
	OK_CELL_DROP,
	OK_CELL_SWAP,
	OK_CELL_OVER,
	OK_CELL_ROT,
	OK_CELL_NIP,
	OK_CELL_TUCK,
	OK_CELL_TWO_DUP,
	OK_CELL_TWO_DROP,
	OK_CELL_DEPTH,
	OK_CELL_CLEAR,
	OK_CELL_ADD,
	OK_CELL_SUBTRACT,
	OK_CELL_MULTIPLY,
	OK_CELL_DIVIDE,
	OK_CELL_MOD,
	OK_CELL_DIVIDE_MOD,
	OK_CELL_NEGATE,
	OK_CELL_ABS,
	OK_CELL_MIN,
	OK_CELL_MAX,
	OK_CELL_ONE_PLUS,
	OK_CELL_ONE_MINUS,
	OK_CELL_AND,
	OK_CELL_OR,
	OK_CELL_XOR,
	OK_CELL_INVERT,
	OK_CELL_LEFT_SHIFT,
	OK_CELL_RIGHT_SHIFT,
	OK_CELL_EQUAL,
	OK_CELL_NOT_EQUAL,
	OK_CELL_LESS,
	OK_CELL_GREATER,
	OK_CELL_LESS_EQUAL,
	OK_CELL_GREATER_EQUAL,
	OK_CELL_UNSIGNED_LESS,
	OK_CELL_ZERO_EQUAL,
	OK_CELL_ZERO_LESS,
	OK_CELL_TRUE,
	OK_CELL_FALSE,
	OK_CELL_DOT,
	OK_CELL_UNSIGNED_DOT,
	OK_CELL_DOT_DECIMAL,
	OK_CELL_DOT_HEX,
	OK_CELL_DOT_STACK,
	OK_CELL_CR,
	OK_CELL_SPACE,
	OK_CELL_EMIT,
	OK_CELL_TYPE,
	OK_CELL_HEX,
	OK_CELL_DECIMAL,
	OK_CELL_EVALUATE,
	OK_CELL_EVAL,
	OK_CELL_TO_RETURN,
	OK_CELL_FROM_RETURN,
	OK_CELL_FETCH_RETURN,
	OK_CELL_I,
	OK_CELL_J,
	OK_CELL_LEAVE,
	OK_CELL_UNLOOP,
	OK_CELL_EXIT,
	OK_CELL_ABORT,

	/* The kinds with operands. */
	OK_CELL_NUMBER,
	OK_CELL_CALL,
	OK_CELL_VALUE,
	OK_CELL_TO,
	OK_CELL_GO,
	OK_CELL_GO_IF_ZERO,
	OK_CELL_DO,
	OK_CELL_DO_MAYBE,
	OK_CELL_LOOP,
	OK_CELL_LOOP_BY,
	OK_CELL_STRING,
	OK_CELL_PRINT,
	OK_CELL_COMMAND
};

/* The words that act while they are read, of the rows of the table after the ones that run. */
enum ok_forth_read {
	OK_READ_COLON = 0,
	OK_READ_SEMICOLON,
	OK_READ_CONSTANT,
	OK_READ_VALUE,
	OK_READ_TO,
	OK_READ_RECURSE,
	OK_READ_IF,
	OK_READ_ELSE,
	OK_READ_THEN,
	OK_READ_DO,
	OK_READ_QUESTION_DO,
	OK_READ_LOOP,
	OK_READ_PLUS_LOOP,
	OK_READ_BEGIN,
	OK_READ_UNTIL,
	OK_READ_AGAIN,
	OK_READ_WHILE,
	OK_READ_REPEAT,
	OK_READ_STRING,
	OK_READ_PRINT,
	OK_READ_DECIMAL_NUMBER,
	OK_READ_HEX_NUMBER,
	OK_READ_LINE_COMMENT,
	OK_READ_COMMENT
};

/* What is left of an output that did not fit: nothing, a piece of the text storage, a piece of the line, the stack. */
enum ok_forth_pending {
	OK_PENDING_NONE = 0,
	OK_PENDING_TEXT,
	OK_PENDING_SOURCE,
	OK_PENDING_STACK
};

/* What is being compiled: nothing, a word of the person's, or a nameless one of flow words outside a definition. */
enum ok_forth_compiling {
	OK_COMPILING_NONE = 0,
	OK_COMPILING_WORD,
	OK_COMPILING_TEMPORARY
};

/* The open control word an entry of the control stack stands for. */
enum ok_forth_control {
	OK_CONTROL_IF = 0,
	OK_CONTROL_ELSE,
	OK_CONTROL_DO,
	OK_CONTROL_BEGIN,
	OK_CONTROL_WHILE
};

/*
 * One built-in word: its name; the kind of its cell, or for one that acts
 * while it is read the member of ok_forth_read; how many numbers it takes
 * from the data stack and how many it leaves; and its bits.
 */
struct ok_forth_builtin {
	const char *name;
	unsigned cell;
	unsigned uses;
	unsigned leaves;
	unsigned flags;
};

/* The built-in words, the ones that run first. */
extern const struct ok_forth_builtin ok_forth_builtins[];
extern const unsigned ok_forth_builtin_count;

/* Drops all that is left to do, without a message. */
void ok_forth_abort(struct zbl_ok_forth *forth);

/* Says what went wrong and drops all that is left to do. */
void ok_forth_error(struct zbl_ok_forth *forth, const char *message);

/* Says what went wrong with a name, which is cut after its limit, and drops all that is left to do. */
void ok_forth_error_name(struct zbl_ok_forth *forth, const char *name, size_t length, const char *suffix);

/* Puts a number on the data stack; 0 when it was full, which is an error. */
int ok_forth_push(struct zbl_ok_forth *forth, int64_t number);

/* Takes a number from the data stack; 0 when it was empty, which is an error. */
int ok_forth_pop(struct zbl_ok_forth *forth, int64_t *number);

/* Puts an entry on the return stack; 0 when it was full, which is an error. */
int ok_forth_return_push(struct zbl_ok_forth *forth, enum zbl_ok_return_kind kind, uint32_t code, int64_t value, int64_t limit);

/* Writes one byte, a '?' for one that cannot be shown. */
void ok_forth_put(struct zbl_ok_forth *forth, char byte);

/* Runs the instruction of one kind; the place is at its first operand. */
void ok_forth_cell_run(struct zbl_ok_forth *forth, unsigned cell);

/* Writes as much of a pending output as fits. */
void ok_forth_pending_write(struct zbl_ok_forth *forth);

#endif
