/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the instructions of a function and the declarations of its locals.
 *
 * The table of opcodes.inc says what follows each instruction's code; reading
 * one instruction gives the code and its immediates, without checking that the
 * numbers name anything.  The validator and what compiles a validated
 * function both read instructions here.
 */

#include "wasm/validate.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The byte that starts the instructions whose codes are a number after it. */
#define INSTRUCTION_PREFIX	0xfcU

/* The largest number after the prefix that has its own code (0xfc00 and the number). */
#define INSTRUCTION_PREFIX_MAX	0xffU

/* The instructions, in the order of their codes. */
static const struct wasm_opcode_info instruction_table[] = {
#define WASM_OPCODE(code, name, text, immediates, takes, gives) {code, WASM_IMMEDIATE_##immediates, text, takes, gives},
#include "wasm/opcodes.inc"
#undef WASM_OPCODE
};

static int instruction_immediates(struct wasm_reader *reader, struct wasm_instruction *instruction);
static int instruction_block(struct wasm_reader *reader, int64_t *block);
static int instruction_table_targets(struct wasm_reader *reader, struct wasm_instruction *instruction);
static int instruction_select_types(struct wasm_reader *reader, struct wasm_instruction *instruction);
static int instruction_try_table(struct wasm_reader *reader, struct wasm_instruction *instruction);
static int instruction_memory(struct wasm_reader *reader, unsigned count);
static int instruction_constant(struct wasm_reader *reader, struct wasm_instruction *instruction);
static int instruction_reftype(struct wasm_reader *reader, uint32_t *type);

/*
 * Finds the table's line of a code; NULL when there is no such instruction.
 */
const struct wasm_opcode_info *
wasm_opcode_find(
	uint32_t code)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The table is in the order of the codes, so it is searched by halves. */
	low = 0U;
	high = sizeof(instruction_table) / sizeof(instruction_table[0]);
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (instruction_table[middle].code < code) {
			low = middle + 1U;
		} else if (instruction_table[middle].code > code) {
			high = middle;
		} else {
			return &instruction_table[middle];
		}
	}

	/* No instruction has that code. */
	return NULL;
}

/*
 * Reads one instruction and its immediates.
 */
int
wasm_instruction_read(
	struct wasm_reader *reader,
	struct wasm_instruction *instruction)
{
	uint32_t code;
	uint32_t number;
	uint8_t byte;
	int status;

	memset(instruction, 0, sizeof(*instruction));
	instruction->offset = reader->at;

	/* Reads the code, with the number that follows the prefix byte. */
	status = wasm_read_byte(reader, &byte);
	if (status != 0)
		return status;

	code = byte;
	if (byte == INSTRUCTION_PREFIX) {
		status = wasm_read_u32(reader, &number, "instruction number");
		if (status != 0)
			return status;

		if (number > INSTRUCTION_PREFIX_MAX)
			return wasm_reader_fail(reader, instruction->offset, "unknown instruction 0xfc %u", (unsigned)number);

		code = (INSTRUCTION_PREFIX << 8) | number;
	}

	/* Looks the instruction up. */
	instruction->info = wasm_opcode_find(code);
	if (instruction->info == NULL)
		return wasm_reader_fail(reader, instruction->offset, "unknown instruction 0x%02x", (unsigned)code);

	/* Reads what follows the code. */
	status = instruction_immediates(reader, instruction);
	if (status != 0)
		return status;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads one clause of a try_table.
 */
int
wasm_clause_read(
	struct wasm_reader *reader,
	struct wasm_clause *clause)
{
	uint32_t start;
	int status;

	memset(clause, 0, sizeof(*clause));

	/* Reads the kind, one of the four. */
	start = reader->at;
	status = wasm_read_byte(reader, &clause->kind);
	if (status != 0)
		return status;

	if (clause->kind > WASM_CLAUSE_CATCH_ALL_REF)
		return wasm_reader_fail(reader, start, "invalid catch kind %u", (unsigned)clause->kind);

	/* Only the two kinds that catch a tag's exceptions name one. */
	if (clause->kind == WASM_CLAUSE_CATCH || clause->kind == WASM_CLAUSE_CATCH_REF) {
		status = wasm_read_u32(reader, &clause->tag, "tag index");
		if (status != 0)
			return status;
	}

	/* Reads where the clause branches to. */
	status = wasm_read_u32(reader, &clause->label, "label");
	if (status != 0)
		return status;

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads a function's declarations of locals, from the start of its body, and
 * makes the list of its parameters' and locals' types, which the caller frees.
 * The reader is left at the first instruction.
 */
int
wasm_body_locals(
	struct wasm_reader *reader,
	const struct wasm_module *module,
	uint32_t function,
	uint8_t **types,
	uint32_t *count)
{
	const struct wasm_signature *signature;
	struct wasm_reader first;
	uint8_t *list;
	uint32_t groups;
	uint32_t group;
	uint32_t repeat;
	uint32_t index;
	uint32_t total;
	uint32_t start;
	uint32_t filled;
	uint8_t type;
	int status;

	/* Counts the locals first, the parameters among them. */
	signature = &module->types[module->functions[function].type];
	first = *reader;
	status = wasm_read_u32(reader, &groups, "local group count");
	if (status != 0)
		return status;

	total = signature->parameters;
	for (group = 0U; group < groups; group++) {
		start = reader->at;
		status = wasm_read_u32(reader, &repeat, "local count");
		if (status != 0)
			return status;

		if (repeat > WASM_MAX_LOCALS - total)
			return wasm_reader_fail(reader, start, "too many locals");

		total += repeat;
		status = wasm_read_type(reader, &type);
		if (status != 0)
			return status;
	}

	/* Allocates the list, one byte for each (at least one, so that the list is never NULL). */
	list = malloc(total + 1U);
	if (list == NULL)
		return ENOMEM;

	/* The parameters come first. */
	filled = signature->parameters;
	if (filled != 0U)
		memcpy(list, module->value_types + signature->first, filled);

	/* Reads the groups again, now to fill in their types; they have already been checked. */
	*reader = first;
	status = wasm_read_u32(reader, &groups, "local group count");
	for (group = 0U; status == 0 && group < groups; group++) {
		status = wasm_read_u32(reader, &repeat, "local count");
		if (status == 0)
			status = wasm_read_type(reader, &type);
		if (status != 0)
			break;

		for (index = 0U; index < repeat; index++)
			list[filled++] = type;
	}

	if (status != 0) {
		free(list);
		return status;
	}

	*types = list;
	*count = total;

	/* Succeeded: the caller owns the list. */
	return 0;
}

/* Reads the immediates of an instruction by their kind. */
static int
instruction_immediates(
	struct wasm_reader *reader,
	struct wasm_instruction *instruction)
{
	int status;

	/* Reads what the table says follows the code. */
	status = 0;
	switch (instruction->info->immediate) {
	case WASM_IMMEDIATE_NONE:
		break;
	case WASM_IMMEDIATE_BLOCK:
		status = instruction_block(reader, &instruction->block);
		break;
	case WASM_IMMEDIATE_INDEX:
		status = wasm_read_u32(reader, &instruction->index, "index");
		break;
	case WASM_IMMEDIATE_TABLE:
		status = instruction_table_targets(reader, instruction);
		break;
	case WASM_IMMEDIATE_INDIRECT:
	case WASM_IMMEDIATE_INDEX_INDEX:
		status = wasm_read_u32(reader, &instruction->index, "index");
		if (status == 0)
			status = wasm_read_u32(reader, &instruction->second, "index");
		break;
	case WASM_IMMEDIATE_TYPES:
		status = instruction_select_types(reader, instruction);
		break;
	case WASM_IMMEDIATE_MEMORY0:
	case WASM_IMMEDIATE_MEMORY1:
	case WASM_IMMEDIATE_MEMORY2:
	case WASM_IMMEDIATE_MEMORY3:
		status = wasm_read_u32(reader, &instruction->index, "alignment");
		if (status == 0)
			status = wasm_read_u32(reader, &instruction->second, "memory offset");
		break;
	case WASM_IMMEDIATE_MEMORY:
		status = instruction_memory(reader, 1U);
		break;
	case WASM_IMMEDIATE_INDEX_MEMORY:
		status = wasm_read_u32(reader, &instruction->index, "index");
		if (status == 0)
			status = instruction_memory(reader, 1U);
		break;
	case WASM_IMMEDIATE_MEMORY_MEMORY:
		status = instruction_memory(reader, 2U);
		break;
	case WASM_IMMEDIATE_REFTYPE:
		status = instruction_reftype(reader, &instruction->index);
		break;
	case WASM_IMMEDIATE_TRY_TABLE:
		status = instruction_try_table(reader, instruction);
		break;
	default:
		status = instruction_constant(reader, instruction);
		break;
	}

	/* Reports what was wrong with them. */
	if (status != 0)
		return status;

	/* Succeeded: the immediates are read. */
	return 0;
}

/* Reads a block's type: empty, one value type, or the number of a function type. */
static int
instruction_block(
	struct wasm_reader *reader,
	int64_t *block)
{
	uint32_t start;
	uint8_t byte;
	int64_t number;
	int status;

	/* The empty type and the value types are one byte, which is looked at before it is taken. */
	start = reader->at;
	if (reader->at < reader->end) {
		byte = reader->bytes[reader->at];
		switch (byte) {
		case WASM_BLOCK_EMPTY:
		case WASM_TYPE_I32:
		case WASM_TYPE_I64:
		case WASM_TYPE_F32:
		case WASM_TYPE_F64:
		case WASM_TYPE_FUNCREF:
		case WASM_TYPE_EXTERNREF:
		case WASM_TYPE_EXNREF:
			reader->at++;
			*block = byte;
			return 0;
		default:
			break;
		}
	}

	/* Anything else is the number of a type, written as a signed 33-bit number that is not negative. */
	status = wasm_read_s33(reader, &number);
	if (status != 0)
		return status;

	if (number < 0)
		return wasm_reader_fail(reader, start, "invalid block type");

	*block = number | WASM_BLOCK_NUMBER;

	/* Succeeded: the type is a function type's number. */
	return 0;
}

/* Reads br_table's depths (kept in place) and its default depth. */
static int
instruction_table_targets(
	struct wasm_reader *reader,
	struct wasm_instruction *instruction)
{
	uint32_t start;
	uint32_t first;
	uint32_t count;
	uint32_t index;
	uint32_t depth;
	int status;

	/* Reads how many depths there are; each takes at least one byte. */
	start = reader->at;
	status = wasm_read_u32(reader, &count, "br_table size");
	if (status != 0)
		return status;

	if (count > reader->end - reader->at)
		return wasm_reader_fail(reader, start, "br_table size %u is more than the body holds", (unsigned)count);

	/* Passes over the depths, keeping where they are. */
	first = reader->at;
	for (index = 0U; index < count; index++) {
		status = wasm_read_u32(reader, &depth, "label");
		if (status != 0)
			return status;
	}

	instruction->index = count;
	instruction->targets.offset = first;
	instruction->targets.length = reader->at - first;

	/* Reads the default depth. */
	status = wasm_read_u32(reader, &instruction->second, "label");
	if (status != 0)
		return status;

	/* Succeeded: the targets are named. */
	return 0;
}

/* Reads the typed select's list of types, keeping the first one. */
static int
instruction_select_types(
	struct wasm_reader *reader,
	struct wasm_instruction *instruction)
{
	uint32_t start;
	uint32_t count;
	uint32_t index;
	uint8_t type;
	int status;

	/* Reads how many types there are. */
	start = reader->at;
	status = wasm_read_u32(reader, &count, "select type count");
	if (status != 0)
		return status;

	if (count > reader->end - reader->at)
		return wasm_reader_fail(reader, start, "select type count %u is more than the body holds", (unsigned)count);

	/* Reads each type. */
	for (index = 0U; index < count; index++) {
		status = wasm_read_type(reader, &type);
		if (status != 0)
			return status;

		if (index == 0U)
			instruction->value = type;
	}

	instruction->index = count;

	/* Succeeded: the types are read. */
	return 0;
}

/* Reads try_table's block type and its clauses (kept in place). */
static int
instruction_try_table(
	struct wasm_reader *reader,
	struct wasm_instruction *instruction)
{
	struct wasm_clause clause;
	uint32_t start;
	uint32_t first;
	uint32_t count;
	uint32_t index;
	int status;

	status = instruction_block(reader, &instruction->block);
	if (status != 0)
		return status;

	/* Reads how many clauses there are; each takes at least one byte. */
	start = reader->at;
	status = wasm_read_u32(reader, &count, "try_table size");
	if (status != 0)
		return status;

	if (count > reader->end - reader->at)
		return wasm_reader_fail(reader, start, "try_table size %u is more than the body holds", (unsigned)count);

	/* Passes over the clauses, keeping where they are. */
	first = reader->at;
	for (index = 0U; index < count; index++) {
		status = wasm_clause_read(reader, &clause);
		if (status != 0)
			return status;
	}

	instruction->index = count;
	instruction->targets.offset = first;
	instruction->targets.length = reader->at - first;

	/* Succeeded: the clauses are named. */
	return 0;
}

/* Reads count memory numbers, each the byte 0 (there is one memory). */
static int
instruction_memory(
	struct wasm_reader *reader,
	unsigned count)
{
	uint32_t start;
	unsigned index;
	uint8_t byte;
	int status;

	/* Each must be the byte zero. */
	for (index = 0U; index < count; index++) {
		start = reader->at;
		status = wasm_read_byte(reader, &byte);
		if (status != 0)
			return status;

		if (byte != 0U)
			return wasm_reader_fail(reader, start, "memory index must be a zero byte");
	}

	/* Succeeded: the memory numbers are read. */
	return 0;
}

/* Reads the bits of a constant of a const instruction. */
static int
instruction_constant(
	struct wasm_reader *reader,
	struct wasm_instruction *instruction)
{
	struct wasm_span span;
	int32_t small;
	int64_t large;
	uint32_t index;
	uint32_t width;
	int status;

	/* Integers are LEB128; floating point numbers are their bytes, the least significant first. */
	switch (instruction->info->immediate) {
	case WASM_IMMEDIATE_I32:
		status = wasm_read_s32(reader, &small);
		if (status != 0)
			return status;

		instruction->value = (uint32_t)small;
		break;
	case WASM_IMMEDIATE_I64:
		status = wasm_read_s64(reader, &large);
		if (status != 0)
			return status;

		instruction->value = (uint64_t)large;
		break;
	case WASM_IMMEDIATE_F32:
	default:
		width = 8U;
		if (instruction->info->immediate == WASM_IMMEDIATE_F32)
			width = 4U;
		status = wasm_read_span(reader, width, &span);
		if (status != 0)
			return status;

		for (index = 0U; index < span.length; index++)
			instruction->value |= (uint64_t)reader->bytes[span.offset + index] << (8U * index);
		break;
	}

	/* Succeeded: the constant's bits are read. */
	return 0;
}

/* Reads a reference type. */
static int
instruction_reftype(
	struct wasm_reader *reader,
	uint32_t *type)
{
	uint32_t start;
	uint8_t byte;
	int is_reference;
	int status;

	/* Reads a value type that must be one of the references. */
	start = reader->at;
	status = wasm_read_type(reader, &byte);
	if (status != 0)
		return status;

	is_reference = wasm_type_is_reference(byte);
	if (is_reference == 0)
		return wasm_reader_fail(reader, start, "expected a reference type, found 0x%02x", (unsigned)byte);

	*type = byte;

	/* Succeeded: the type is read. */
	return 0;
}
