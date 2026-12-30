/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly's code units (vm/raw.h): the check of a unit when it is made,
 * and the loop that runs one.
 */

#define VM_SLOT_API 1

#include "vm/interpreter-run.h"
#include "vm/raw.h"

#include <errno.h>
#include <stdlib.h>

/* The operations of vm/raw-ops.inc: their names, lengths and operands. */
#define VM_RAW_OPERATION(name, words, operands)	{ #name, words, operands },
const struct vm_raw_op_info vm_raw_ops[VM_RAW_OP_COUNT] = {
#include "vm/raw-ops.inc"
};
#undef VM_RAW_OPERATION

static int raw_length(const struct vm_code *code, uint32_t offset, uint32_t *length);
static int raw_check_operands(const struct vm_code *code, uint32_t offset, const uint8_t *starts);
static int raw_check_register(const struct vm_code *code, char kind, uint32_t number);
static int raw_check_target(const struct vm_code *code, uint32_t offset, const uint8_t *starts, uint32_t difference);
static int raw_check_special(const struct vm_code *code, uint32_t offset, const uint8_t *starts);

/*
 * Checks a unit of WebAssembly's before it is made: every operation is known
 * and whole, every register, branch, function and global number is in range,
 * and the code cannot run off its end.  Returns 0, or EINVAL with the word
 * offset of the fault (the number of words for running off), or ENOMEM.
 */
int
vm_raw_check(
	const struct vm_code *code,
	uint32_t *bad_offset)
{
	uint8_t *starts;
	uint32_t offset;
	uint32_t length;
	uint32_t last;
	uint32_t operation;
	int error;

	/* A unit with no instruction, with fewer registers than parameters, or with more than a number names, is refused. */
	*bad_offset = 0;
	if (code->word_count == 0 || code->register_count < code->parameter_count)
		return EINVAL;
	if (code->register_count > VM_RAW_REGISTERS_MAX || code->parameter_count > VM_RAW_VALUES_MAX)
		return EINVAL;

	/* The kinds of a JavaScript function do not apply, and the loop has no handlers yet. */
	if ((code->flags & ~(VM_CODE_WASM | VM_CODE_RAW)) != 0U || code->handler_count != 0U)
		return EINVAL;

	/* One mark a word: whether an instruction starts there. */
	starts = calloc(code->word_count, 1);
	if (starts == NULL)
		return ENOMEM;

	/* Walks the instructions: each operation known and whole inside the code. */
	offset = 0;
	last = 0;
	error = 0;
	while (offset < code->word_count) {
		error = raw_length(code, offset, &length);
		if (error != 0)
			break;
		starts[offset] = 1;
		last = offset;
		offset += length;
	}

	/* Checks each instruction's operands against the marks. */
	if (error == 0) {
		offset = 0;
		while (offset < code->word_count) {
			error = raw_check_operands(code, offset, starts);
			if (error != 0)
				break;
			(void)raw_length(code, offset, &length);
			offset += length;
		}
	}

	/* The code must not run off its end. */
	if (error == 0) {
		operation = code->words[last] & 0xFFFFU;
		if (operation != VM_RAW_JUMP && operation != VM_RAW_BR_TABLE &&
		    operation != VM_RAW_RETURN && operation != VM_RAW_UNREACHABLE) {
			offset = code->word_count;
			error = EINVAL;
		}
	}

	/* The marks are no longer needed. */
	free(starts);
	if (error != 0) {
		*bad_offset = offset;
		return error;
	}

	/* Succeeded: the code may be run. */
	return 0;
}

/*
 * Runs the instructions of the frame and of the frames of WebAssembly it
 * calls.
 */
int
vm_raw_run(
	struct interpreter *run)
{
	UNUSED_PARAMETER(run);

	/* No instruction is run yet. */
	return ENOTSUP;
}

/* Tells how many words the instruction at offset has: EINVAL for one unknown or cut off by the end. */
static int
raw_length(
	const struct vm_code *code,
	uint32_t offset,
	uint32_t *length)
{
	uint32_t operation;
	uint32_t left;
	uint64_t whole;

	/* The operation must be one there is. */
	operation = code->words[offset] & 0xFFFFU;
	if (operation >= VM_RAW_OP_COUNT)
		return EINVAL;

	/* The words from here to the end; a fixed length must fit in them. */
	left = code->word_count - offset;
	whole = vm_raw_ops[operation].words;

	/* BR_TABLE and COLD say their length in their second word. */
	if (operation == VM_RAW_BR_TABLE) {
		if (left < 2U)
			return EINVAL;
		whole = (uint64_t)code->words[offset + 1U] + 3U;
	} else if (operation == VM_RAW_COLD) {
		if (left < 2U)
			return EINVAL;
		whole = code->words[offset + 1U];
		if (whole < 2U)
			return EINVAL;
	}

	/* The whole instruction is inside the code. */
	if (whole > left)
		return EINVAL;

	/* Succeeded: its length. */
	*length = (uint32_t)whole;
	return 0;
}

/* Checks the operands of the instruction at offset. */
static int
raw_check_operands(
	const struct vm_code *code,
	uint32_t offset,
	const uint8_t *starts)
{
	const struct vm_raw_op_info *info;
	const char *token;
	uint32_t operation;
	uint32_t word;
	uint32_t index;
	int error;

	/* The operation's own check for those the table cannot say. */
	operation = code->words[offset] & 0xFFFFU;
	info = &vm_raw_ops[operation];
	if (info->operands[0] == 'C') {
		error = raw_check_special(code, offset, starts);
		if (error != 0)
			return error;
		return 0;
	}

	/* The register in the first word's high half. */
	token = info->operands;
	error = raw_check_register(code, *token, code->words[offset] >> 16);
	if (error != 0)
		return error;
	token++;

	/* Each further word, by its token. */
	for (index = 1; *token != '\0'; index++) {
		token++;
		word = code->words[offset + index];
		switch (*token) {
		case 'I':
			token++;
			break;
		case 'J':
			error = raw_check_target(code, offset, starts, word);
			token++;
			break;
		case 'G':
			if (word >= code->source_end)
				error = EINVAL;
			token++;
			break;
		case 'F':
			if (word >= code->source_start)
				error = EINVAL;
			token++;
			break;
		default:
			/* Two register halves, the low one first. */
			error = raw_check_register(code, token[0], word & 0xFFFFU);
			if (error == 0)
				error = raw_check_register(code, token[1], word >> 16);
			token += 2;
			break;
		}
		if (error != 0)
			return error;
	}

	/* Succeeded: the operands are in range. */
	return 0;
}

/* Checks one register half: a register written or read must be in the frame, an unused half zero. */
static int
raw_check_register(
	const struct vm_code *code,
	char kind,
	uint32_t number)
{
	/* The unused half is zero. */
	if (kind == '-') {
		if (number != 0U)
			return EINVAL;
		return 0;
	}

	/* A register of the frame. */
	if (number >= code->register_count)
		return EINVAL;

	/* Succeeded: the register is the frame's. */
	return 0;
}

/* Checks a branch: its target is the start of an instruction. */
static int
raw_check_target(
	const struct vm_code *code,
	uint32_t offset,
	const uint8_t *starts,
	uint32_t difference)
{
	uint32_t target;

	/* The difference is signed: the sum wraps back for a branch backwards. */
	target = offset + difference;
	if (target >= code->word_count || starts[target] == 0)
		return EINVAL;

	/* Succeeded: the branch lands on an instruction. */
	return 0;
}

/* Checks the operations whose operands the table cannot say. */
static int
raw_check_special(
	const struct vm_code *code,
	uint32_t offset,
	const uint8_t *starts)
{
	uint32_t operation;
	uint32_t first;
	uint32_t count;
	uint32_t arguments;
	uint32_t results;
	uint32_t index;
	int error;

	/* The operation and the register of the first word. */
	operation = code->words[offset] & 0xFFFFU;
	first = code->words[offset] >> 16;
	switch (operation) {
	case VM_RAW_ENTER:
	case VM_RAW_RETURN:
		/* The count registers from the first are the frame's; a function has at most so many results. */
		count = code->words[offset + 1U];
		if ((uint64_t)first + count > code->register_count)
			return EINVAL;
		if (operation == VM_RAW_RETURN && count > VM_RAW_VALUES_MAX)
			return EINVAL;
		break;
	case VM_RAW_BR_TABLE:
		/* The index's register, then each target. */
		if (first >= code->register_count)
			return EINVAL;
		count = code->words[offset + 1U];
		for (index = 0; index <= count; index++) {
			error = raw_check_target(code, offset, starts, code->words[offset + 2U + index]);
			if (error != 0)
				return error;
		}
		break;
	case VM_RAW_CALL:
		/* The arguments and the results are in the frame, the function is one of the instance's, and the last word is zero. */
		arguments = code->words[offset + 1U] & 0xFFFFU;
		results = code->words[offset + 1U] >> 16;
		if (arguments > VM_RAW_VALUES_MAX || results > VM_RAW_VALUES_MAX)
			return EINVAL;
		count = arguments;
		if (results > count)
			count = results;
		if ((uint64_t)first + count > code->register_count)
			return EINVAL;
		if (code->words[offset + 2U] >= code->source_start || code->words[offset + 3U] != 0U)
			return EINVAL;
		break;
	default:
		/* COLD: the host's own words; only the first register can be checked here. */
		if (first > code->register_count)
			return EINVAL;
		break;
	}

	/* Succeeded: the operands are in range. */
	return 0;
}
