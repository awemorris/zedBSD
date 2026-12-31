/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the instructions of a module and validating its functions, constant
 * expressions and segments before anything is compiled or run.
 *
 * The instructions come from the table in opcodes.inc; the reader of one
 * instruction is shared with what compiles a validated function.
 *
 * Fallible functions return 0, EINVAL (the message is in the error) or
 * ENOMEM.
 */

#ifndef KEILAND_BROWSER_WASM_VALIDATE_H
#define KEILAND_BROWSER_WASM_VALIDATE_H

#include "wasm/module.h"
#include "wasm/reader.h"

#include <stdint.h>

/* The most locals a function has, its parameters among them. */
#define WASM_MAX_LOCALS		50000U

/* The instructions, by their codes in a module (the ones after 0xfc have 0xfc00 added). */
enum wasm_opcode {
#define WASM_OPCODE(code, name, text, immediates, takes, gives) WASM_OP_##name = code,
#include "wasm/opcodes.inc"
#undef WASM_OPCODE
	WASM_OP_LIMIT
};

/* What follows an instruction's code, by its kind. */
enum wasm_immediate {
	WASM_IMMEDIATE_NONE,
	WASM_IMMEDIATE_BLOCK,		/* a block's type */
	WASM_IMMEDIATE_INDEX,		/* one number */
	WASM_IMMEDIATE_TABLE,		/* br_table's depths and default */
	WASM_IMMEDIATE_INDIRECT,	/* a type and a table */
	WASM_IMMEDIATE_TYPES,		/* select's types */
	WASM_IMMEDIATE_MEMORY0,		/* an alignment of at most 2 to the 0, and an offset */
	WASM_IMMEDIATE_MEMORY1,
	WASM_IMMEDIATE_MEMORY2,
	WASM_IMMEDIATE_MEMORY3,
	WASM_IMMEDIATE_MEMORY,		/* memory 0, one byte */
	WASM_IMMEDIATE_INDEX_MEMORY,	/* a data segment and memory 0 */
	WASM_IMMEDIATE_MEMORY_MEMORY,	/* memory 0 twice */
	WASM_IMMEDIATE_INDEX_INDEX,	/* two numbers */
	WASM_IMMEDIATE_I32,
	WASM_IMMEDIATE_I64,
	WASM_IMMEDIATE_F32,
	WASM_IMMEDIATE_F64,
	WASM_IMMEDIATE_REFTYPE,
	WASM_IMMEDIATE_TRY_TABLE	/* a block's type and the clauses of a try_table */
};

/* What a clause of a try_table catches, and whether it also gives the exception itself. */
enum wasm_clause_kind {
	WASM_CLAUSE_CATCH,		/* a tag's exceptions: what they carry */
	WASM_CLAUSE_CATCH_REF,		/* the same, then the exception */
	WASM_CLAUSE_CATCH_ALL,		/* any exception: nothing */
	WASM_CLAUSE_CATCH_ALL_REF	/* any exception: the exception */
};

/* One clause of a try_table. */
struct wasm_clause {
	uint8_t kind;
	uint32_t tag;			/* of the two kinds that name one */
	uint32_t label;			/* the depth of its branch, counted outside the try_table */
};

/* One instruction of the table. */
struct wasm_opcode_info {
	uint16_t code;
	uint8_t immediate;
	const char *text;
	const char *takes;
	const char *gives;
};

/* One instruction read from a body, with its immediates. */
struct wasm_instruction {
	const struct wasm_opcode_info *info;
	uint32_t offset;		/* of its first byte */
	uint32_t index;			/* the first number: a local's, a function's, a depth, an alignment */
	uint32_t second;		/* the second: a table's, a memory's offset, br_table's default */
	uint64_t value;			/* a constant's bits, or select's one type */
	int64_t block;			/* a block's type: 0x40, a type's byte, or a type's number with WASM_BLOCK_NUMBER */
	struct wasm_span targets;	/* br_table's depths or try_table's clauses, still encoded, with their count in index */
};

/* Set in an instruction's block type when it is the number of a function type. */
#define WASM_BLOCK_NUMBER	((int64_t)1 << 40)

/* The block type of a block that takes and gives nothing. */
#define WASM_BLOCK_EMPTY	0x40

const struct wasm_opcode_info *wasm_opcode_find(uint32_t code);
int wasm_instruction_read(struct wasm_reader *reader, struct wasm_instruction *instruction);
int wasm_clause_read(struct wasm_reader *reader, struct wasm_clause *clause);
int wasm_body_locals(struct wasm_reader *reader, const struct wasm_module *module, uint32_t function, uint8_t **types, uint32_t *count);

int wasm_function_check(const struct wasm_module *module, uint32_t function, const uint8_t *declared, struct wasm_error *error);
int wasm_module_check(const struct wasm_module *module, struct wasm_error *error);

/* Asked before each function; anything but 0 ends the check with ECANCELED. */
typedef int (*wasm_check_stop)(void *context);
int wasm_module_check_until(const struct wasm_module *module, wasm_check_stop stop, void *context, struct wasm_error *error);

#endif
