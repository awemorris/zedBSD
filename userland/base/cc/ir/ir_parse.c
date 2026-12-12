/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text form of IR: reading.
 *
 * The reader takes untrusted text line by line, never reads past its end,
 * and always ends.  Registers and blocks are mapped from their numbers in
 * the text to the function's own as they are met; a function is checked to
 * define every block it names before it is accepted.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"

/*
 * The reader's position and the function being built.  It holds the text,
 * the position, line and column, the module, the current function and its
 * builder, the table of aggregate layouts, and the maps from text block and
 * register numbers to the function's own.  It lives for one ir_parse call.
 */
struct parse_state;

ZC_STUB_STATIC static int parse_line(struct parse_state *state);
ZC_STUB_STATIC static int parse_agg(struct parse_state *state);
ZC_STUB_STATIC static int parse_object(struct parse_state *state);
ZC_STUB_STATIC static int parse_object_body_line(struct parse_state *state, struct ir_symbol *symbol, uint64_t *filled);
ZC_STUB_STATIC static int parse_declare(struct parse_state *state);
ZC_STUB_STATIC static int parse_func_head(struct parse_state *state);
ZC_STUB_STATIC static int parse_slot(struct parse_state *state);
ZC_STUB_STATIC static int parse_label(struct parse_state *state);
ZC_STUB_STATIC static int parse_inst(struct parse_state *state);
ZC_STUB_STATIC static int parse_opcode(struct parse_state *state, enum ir_op *op, enum ir_cond *cond, enum ir_type *type, enum ir_type *from);
ZC_STUB_STATIC static int parse_operand(struct parse_state *state, enum ir_type type, struct ir_operand *operand);
ZC_STUB_STATIC static int parse_address(struct parse_state *state, struct ir_operand *base, int64_t *offset);
ZC_STUB_STATIC static int parse_call(struct parse_state *state, ir_vreg result, enum ir_type type);
ZC_STUB_STATIC static int parse_switch(struct parse_state *state, enum ir_type type);
ZC_STUB_STATIC static int parse_atomic(struct parse_state *state, ir_vreg result, const char *opcode);
ZC_STUB_STATIC static int parse_order(struct parse_state *state, enum ir_memory_order *order);
ZC_STUB_STATIC static int parse_int(struct parse_state *state, int64_t *value);
ZC_STUB_STATIC static int parse_uint(struct parse_state *state, uint64_t *value);
ZC_STUB_STATIC static int parse_name(struct parse_state *state, char prefix, const char **name, size_t *length);
ZC_STUB_STATIC static int parse_string(struct parse_state *state, struct zc_buf *text);
ZC_STUB_STATIC static int expect_word(struct parse_state *state, const char *word);
ZC_STUB_STATIC static int at_word(struct parse_state *state, const char *word);
ZC_STUB_STATIC static void skip_blanks(struct parse_state *state);
ZC_STUB_STATIC static ir_vreg vreg_map(struct parse_state *state, unsigned long number, enum ir_type type, int is_definition);
ZC_STUB_STATIC static struct ir_block *block_map(struct parse_state *state, unsigned long number);
ZC_STUB_STATIC static int finish_func(struct parse_state *state);
ZC_STUB_STATIC static void parse_error(struct parse_state *state, const char *what);

/*
 * Reads the text form into module, which the caller initialized.
 */
int
ir_parse(
	const char *text,
	size_t length,
	const char *name,
	struct ir_module *module)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(module);

	ZC_STUB();
	return -1;
}

/* Reads one line of the text form. */
ZC_STUB_STATIC static int
parse_line(
	struct parse_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
	return 0;
}

/* Reads an aggregate layout definition. */
ZC_STUB_STATIC static int
parse_agg(
	struct parse_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
	return 0;
}

/* Reads an object definition and its body. */
ZC_STUB_STATIC static int
parse_object(
	struct parse_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
	return 0;
}

/* Reads one bytes or ptr line of an object body. */
ZC_STUB_STATIC static int
parse_object_body_line(
	struct parse_state *state,
	struct ir_symbol *symbol,
	uint64_t *filled)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(filled);

	ZC_STUB();
	return 0;
}

/* Reads a declaration of an external function or object. */
ZC_STUB_STATIC static int
parse_declare(
	struct parse_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
	return 0;
}

/* Reads a function head with its parameters and return type. */
ZC_STUB_STATIC static int
parse_func_head(
	struct parse_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
	return 0;
}

/* Reads a slot definition. */
ZC_STUB_STATIC static int
parse_slot(
	struct parse_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
	return 0;
}

/* Reads a block label and starts the block. */
ZC_STUB_STATIC static int
parse_label(
	struct parse_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
	return 0;
}

/* Reads one instruction. */
ZC_STUB_STATIC static int
parse_inst(
	struct parse_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
	return 0;
}

/* Reads an opcode with its condition and types. */
ZC_STUB_STATIC static int
parse_opcode(
	struct parse_state *state,
	enum ir_op *op,
	enum ir_cond *cond,
	enum ir_type *type,
	enum ir_type *from)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(cond);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(from);

	ZC_STUB();
	return 0;
}

/* Reads one operand of type. */
ZC_STUB_STATIC static int
parse_operand(
	struct parse_state *state,
	enum ir_type type,
	struct ir_operand *operand)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(operand);

	ZC_STUB();
	return 0;
}

/* Reads an address operand [base+offset]. */
ZC_STUB_STATIC static int
parse_address(
	struct parse_state *state,
	struct ir_operand *base,
	int64_t *offset)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
	return 0;
}

/* Reads a call's callee, arguments and marks. */
ZC_STUB_STATIC static int
parse_call(
	struct parse_state *state,
	ir_vreg result,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(result);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Reads a switch with its case table. */
ZC_STUB_STATIC static int
parse_switch(
	struct parse_state *state,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Reads an atomic operation and its orders. */
ZC_STUB_STATIC static int
parse_atomic(
	struct parse_state *state,
	ir_vreg result,
	const char *opcode)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(result);
	ZC_UNUSED_PARAMETER(opcode);

	ZC_STUB();
	return 0;
}

/* Reads a memory order word. */
ZC_STUB_STATIC static int
parse_order(
	struct parse_state *state,
	enum ir_memory_order *order)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(order);

	ZC_STUB();
	return 0;
}

/* Reads a signed decimal or hexadecimal integer. */
ZC_STUB_STATIC static int
parse_int(
	struct parse_state *state,
	int64_t *value)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Reads an unsigned decimal or hexadecimal integer. */
ZC_STUB_STATIC static int
parse_uint(
	struct parse_state *state,
	uint64_t *value)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Reads a name after its prefix character. */
ZC_STUB_STATIC static int
parse_name(
	struct parse_state *state,
	char prefix,
	const char **name,
	size_t *length)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(prefix);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return 0;
}

/* Reads a quoted string with escapes. */
ZC_STUB_STATIC static int
parse_string(
	struct parse_state *state,
	struct zc_buf *text)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(text);

	ZC_STUB();
	return 0;
}

/* Reads a required word or reports it missing. */
ZC_STUB_STATIC static int
expect_word(
	struct parse_state *state,
	const char *word)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(word);

	ZC_STUB();
	return 0;
}

/* Tells whether the next word is word, consuming it if so. */
ZC_STUB_STATIC static int
at_word(
	struct parse_state *state,
	const char *word)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(word);

	ZC_STUB();
	return 0;
}

/* Skips spaces and tabs. */
ZC_STUB_STATIC static void
skip_blanks(
	struct parse_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
}

/* Maps a text register number to the function's register, creating it at its definition. */
ZC_STUB_STATIC static ir_vreg
vreg_map(
	struct parse_state *state,
	unsigned long number,
	enum ir_type type,
	int is_definition)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(number);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(is_definition);

	ZC_STUB();
	return 0;
}

/* Maps a text block number to the function's block, creating it at first mention. */
ZC_STUB_STATIC static struct ir_block *
block_map(
	struct parse_state *state,
	unsigned long number)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(number);

	ZC_STUB();
	return NULL;
}

/* Every mapped block defined, vreg types agree. */
ZC_STUB_STATIC static int
finish_func(
	struct parse_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
	return 0;
}

/* Reports a syntax error at the current position. */
ZC_STUB_STATIC static void
parse_error(
	struct parse_state *state,
	const char *what)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(what);

	ZC_STUB();
}
