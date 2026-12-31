/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The small Forth that reads the boot loader's command line.
 *
 * It takes one typed line at a time and runs it a few words at a time,
 * answering with the text to show, the loader's commands to do and when the
 * line is over, so that the loader can look at the keyboard between steps
 * and stop a loop that never ends.  A person can make words of their own,
 * which stay until the loader is left.  Numbers are 64 bits and signed and
 * no word reads or writes memory: a string is a place and a length in the
 * interpreter's own storage and is checked when it is used.
 *
 * It is freestanding and pure: the caller keeps one interpreter in static
 * storage, nothing is allocated, and it knows no firmware and no screen.
 */

#ifndef KERN_BOOTLOADER_COMMON_OK_FORTH_H
#define KERN_BOOTLOADER_COMMON_OK_FORTH_H

#include <stddef.h>
#include <stdint.h>

#include "bootloader/common/ok-prompt.h"

/* The room of the interpreter. */
#define ZBL_OK_STACK_MAX	64U
#define ZBL_OK_RETURN_MAX	64U
#define ZBL_OK_CODE_MAX		2048U
#define ZBL_OK_WORD_MAX		128U
#define ZBL_OK_NAME_MAX		31U
#define ZBL_OK_TEXT_MAX		4096U
#define ZBL_OK_SOURCE_MAX	5U
#define ZBL_OK_CONTROL_MAX	32U
#define ZBL_OK_OUT_MAX		256U

/* The place of an interpreter that is reading text instead of running code. */
#define ZBL_OK_NOWHERE		0xffffffffU

/* What the interpreter wants from its caller. */
enum zbl_ok_state {
	/* The line is done; the next one can be given. */
	ZBL_OK_READY = 0,

	/* The steps ran out; call again. */
	ZBL_OK_RUNNING,

	/* There is text to show; take it and call again. */
	ZBL_OK_OUTPUT,

	/* A command of the loader is to be done; do it and call again. */
	ZBL_OK_COMMAND
};

/* A command of the loader; takes_line says that the text after it is its own. */
struct zbl_ok_command {
	const char *name;
	int takes_line;
};

/* What a word made by the person is. */
enum zbl_ok_word_kind {
	ZBL_OK_WORD_COLON = 0,
	ZBL_OK_WORD_CONSTANT,
	ZBL_OK_WORD_VALUE
};

/* A word made by the person; code is where a definition starts, and value what a constant or a value holds. */
struct zbl_ok_word {
	char name[ZBL_OK_NAME_MAX + 1U];
	enum zbl_ok_word_kind kind;
	uint32_t code;
	int64_t value;
};

/* What an entry of the return stack is. */
enum zbl_ok_return_kind {
	ZBL_OK_RETURN_CALL = 0,
	ZBL_OK_RETURN_LOOP,
	ZBL_OK_RETURN_KEPT
};

/* One entry of the return stack: where a call goes back to, a loop with its counter, or a number put aside. */
struct zbl_ok_return {
	enum zbl_ok_return_kind kind;
	uint32_t code;
	int64_t value;
	int64_t limit;
};

/* A text being read: the typed line, or a piece of the text storage; back is where the code goes on after it. */
struct zbl_ok_source {
	const char *bytes;
	size_t length;
	size_t position;
	uint32_t back;
};

/* One open control word of a definition: which word it was, and the cell to be filled in or gone back to. */
struct zbl_ok_control {
	unsigned kind;
	uint32_t code;
};

/*
 * The interpreter.
 *
 * The caller keeps one, static, and only ok-forth*.c look inside it.  All
 * that a run needs is here, so that a run can stop after any step.
 */
struct zbl_ok_forth {
	/* The loader's commands, which the caller keeps. */
	const struct zbl_ok_command *commands;
	unsigned command_count;

	/* The numbers, and the return stack. */
	int64_t stack[ZBL_OK_STACK_MAX];
	unsigned depth;
	struct zbl_ok_return returns[ZBL_OK_RETURN_MAX];
	unsigned return_depth;

	/* The code and the text of the definitions; kept is what stays when a line is over. */
	int64_t code[ZBL_OK_CODE_MAX];
	uint32_t code_used;
	uint32_t code_kept;
	char text[ZBL_OK_TEXT_MAX];
	uint32_t text_used;
	uint32_t text_kept;

	/* The words made by the person; a word being made stands after the last one and is not counted yet. */
	struct zbl_ok_word words[ZBL_OK_WORD_MAX];
	unsigned word_count;

	/* The typed line, and the texts being read, the innermost last. */
	char line[ZBL_OK_LINE_MAX + 1U];
	struct zbl_ok_source sources[ZBL_OK_SOURCE_MAX];
	unsigned source_depth;

	/* What is being compiled, where it starts and its open control words. */
	unsigned compiling;
	uint32_t compile_start;
	struct zbl_ok_control control[ZBL_OK_CONTROL_MAX];
	unsigned control_depth;

	/* The cell run next, and the base numbers are read and written in. */
	uint32_t place;
	unsigned base;

	/* A long output not yet all in out: a text, or the stack. */
	unsigned pending;
	uint32_t pending_offset;
	uint32_t pending_length;

	/* The command to be done. */
	int command_set;
	unsigned command;
	struct zbl_ok_text argument;

	/* The output; out_open says that its last line is not ended. */
	char out[ZBL_OK_OUT_MAX];
	size_t out_length;
	int out_open;
};

_Static_assert(sizeof(struct zbl_ok_forth) <= 32768U, "the interpreter fits the loader's static storage");

/* Empties the interpreter; commands must stay for as long as it is used. */
void zbl_ok_forth_init(struct zbl_ok_forth *forth, const struct zbl_ok_command *commands, unsigned command_count);

/* Gives the next line, only to an interpreter that is READY; the line is copied. */
void zbl_ok_forth_line(struct zbl_ok_forth *forth, const char *line, size_t length);

/* Goes on for at most a number of steps; a step is one word read or one cell run. */
enum zbl_ok_state zbl_ok_forth_step(struct zbl_ok_forth *forth, unsigned steps);

/* The text to show, and how much of it was shown; both are for OUTPUT. */
struct zbl_ok_text zbl_ok_forth_output(const struct zbl_ok_forth *forth);
void zbl_ok_forth_taken(struct zbl_ok_forth *forth, size_t length);

/* The command to do and the text after it, which is empty for one that takes none; the text holds until the next call. */
unsigned zbl_ok_forth_command(const struct zbl_ok_forth *forth, struct zbl_ok_text *argument);

/* Drops all that is left to do: with a message, or without one for NULL, or because the person stopped it. */
void zbl_ok_forth_refuse(struct zbl_ok_forth *forth, const char *message);
void zbl_ok_forth_stop(struct zbl_ok_forth *forth);

/* Whether a definition is open, so that the prompt is another one. */
int zbl_ok_forth_compiling(const struct zbl_ok_forth *forth);

/* The names of all words: the person's from the newest, the built-in ones, the commands; NULL after the last. */
const char *zbl_ok_forth_name(const struct zbl_ok_forth *forth, unsigned index);

#endif
