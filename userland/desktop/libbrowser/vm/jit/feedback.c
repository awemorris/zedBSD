/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The type feedback of numbers (feedback.h): the making and the end of a code
 * unit's table, and the record the C side writes from the operands of an
 * instruction.  Nothing here makes a cell, so a record may be written at any
 * point of the machine code's way to an instruction's own function.  The
 * optimizing compiler reads the record through a copy (vm_jit_feedback_seen),
 * and a version's exit adds what its own operation saw
 * (vm_jit_feedback_result).
 */

#include "vm/jit/feedback.h"
#include "vm/jit/ir.h"
#include "vm/jit/jit.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "vm/interpreter-run.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>

static unsigned feedback_operands(uint32_t opcode);
static void feedback_note_value(struct vm_jit_fb_arith *slot, vm_value value);

/*
 * Makes the table of a code unit, with a slot for every instruction of it
 * that records its numbers and every slot empty.
 *
 * Returns NULL when there is no memory for it or the unit has no such
 * instruction: the unit is then compiled without records.
 */
struct vm_jit_feedback *
vm_jit_feedback_new(
	const struct vm_code *code)
{
	struct vm_jit_feedback *feedback;
	uint32_t count;
	uint32_t slot;
	uint32_t pc;
	unsigned operands;

	/* The slots the unit needs, instruction after instruction. */
	count = 0;
	pc = 0;
	while (pc < code->word_count) {
		/* The compile refuses words that are no instructions, so there is nothing to record for them. */
		if (code->words[pc] >= VM_OPCODE_COUNT)
			return NULL;

		/* An instruction that records has a slot of its own. */
		operands = feedback_operands(code->words[pc]);
		if (operands != 0U)
			count++;
		pc += 1U + vm_opcodes[code->words[pc]].operand_count;
	}

	/* A unit with none has no table. */
	if (count == 0U)
		return NULL;

	/* The table. */
	feedback = calloc(1, sizeof(*feedback));
	if (feedback == NULL)
		return NULL;
	feedback->version = VM_JIT_FEEDBACK_VERSION;
	feedback->count = count;
	feedback->word_count = code->word_count;

	/* The slot of each word. */
	feedback->index = malloc((size_t)code->word_count * sizeof(*feedback->index));
	if (feedback->index == NULL) {
		vm_jit_feedback_free(feedback);
		return NULL;
	}

	/* The slots, all empty. */
	feedback->slots = calloc(count, sizeof(*feedback->slots));
	if (feedback->slots == NULL) {
		vm_jit_feedback_free(feedback);
		return NULL;
	}

	/* No word has a slot until an instruction that records begins at it. */
	for (pc = 0; pc < code->word_count; pc++)
		feedback->index[pc] = VM_JIT_FEEDBACK_NONE;

	/* The slots go to the instructions in their order. */
	slot = 0;
	pc = 0;
	while (pc < code->word_count) {
		operands = feedback_operands(code->words[pc]);
		if (operands != 0U) {
			feedback->index[pc] = slot;
			slot++;
		}
		pc += 1U + vm_opcodes[code->words[pc]].operand_count;
	}

	/* Succeeded: the unit's table. */
	return feedback;
}

/*
 * Frees a table and what it holds (NULL for none).  No machine code of the
 * unit may run any more, for it writes into the slots.
 */
void
vm_jit_feedback_free(
	struct vm_jit_feedback *feedback)
{
	/* Nothing was made. */
	if (feedback == NULL)
		return;

	/* What it holds, then the table. */
	free(feedback->index);
	free(feedback->slots);
	free(feedback);
}

/*
 * Gives the slot of the instruction at pc, or VM_JIT_FEEDBACK_NONE for an
 * instruction that records nothing and a table that is none.
 */
uint32_t
vm_jit_feedback_slot(
	const struct vm_jit_feedback *feedback,
	uint32_t pc)
{
	/* No table. */
	if (feedback == NULL)
		return VM_JIT_FEEDBACK_NONE;

	/* A place outside the unit. */
	if (pc >= feedback->word_count)
		return VM_JIT_FEEDBACK_NONE;

	/* The instruction's. */
	return feedback->index[pc];
}

/*
 * Records the kinds of the operands of the instruction at run->pc, which the
 * running frame's registers hold, into its slot.  A unit with no table, and an
 * instruction with no slot, are left.  It reads the frame and writes bytes.
 */
void
vm_jit_feedback_note(
	struct interpreter *run)
{
	struct vm_jit_feedback *feedback;
	struct vm_jit_fb_arith *slot;
	const uint32_t *op;
	const vm_value *registers;
	uint32_t place;
	unsigned operands;
	unsigned index;

	/* A unit the compilers hold no state or no table of. */
	if (run->code->jit == NULL)
		return;
	feedback = run->code->jit->feedback;

	/* The instruction's slot. */
	place = vm_jit_feedback_slot(feedback, run->pc);
	if (place == VM_JIT_FEEDBACK_NONE)
		return;
	slot = &feedback->slots[place];

	/* Its operands, which are the registers after the destination. */
	op = &run->code->words[run->pc];
	registers = &run->realm->stack[run->base + FRAME_HEADER];
	operands = feedback_operands(op[0]);
	for (index = 0; index < operands; index++)
		feedback_note_value(slot, registers[op[2U + index]]);
}

/*
 * Copies what each instruction of the unit was seen to work on into seen, one
 * byte of VM_JIT_IR_SEEN_* bits for each of the unit's words
 * (vm_jit_feedback_bits).
 */
void
vm_jit_feedback_seen(
	const struct vm_jit_feedback *feedback,
	uint8_t *seen)
{
	uint32_t pc;

	assert(feedback != NULL);
	assert(seen != NULL);

	/* Each word of the unit, by the slot the instruction there has. */
	for (pc = 0; pc < feedback->word_count; pc++)
		seen[pc] = (uint8_t)vm_jit_feedback_bits(feedback, pc);
}

/*
 * Gives what the instruction at pc was seen to work on, as VM_JIT_IR_SEEN_*
 * bits (ir.h).  A table that is none, a word with no slot, and a slot no
 * operand was recorded in, give 0.
 */
uint32_t
vm_jit_feedback_bits(
	const struct vm_jit_feedback *feedback,
	uint32_t pc)
{
	const struct vm_jit_fb_arith *slot;
	uint32_t place;
	uint32_t bits;

	/* A word with no slot has nothing recorded. */
	place = vm_jit_feedback_slot(feedback, pc);
	if (place == VM_JIT_FEEDBACK_NONE)
		return 0;

	/* The kinds the bytes of the slot say were seen. */
	slot = &feedback->slots[place];
	bits = 0;
	if (slot->int32 != 0U)
		bits |= VM_JIT_IR_SEEN_INT32;
	if (slot->double_ != 0U)
		bits |= VM_JIT_IR_SEEN_DOUBLE;
	if (slot->other != 0U)
		bits |= VM_JIT_IR_SEEN_OTHER;
	if (slot->result_double != 0U)
		bits |= VM_JIT_IR_SEEN_RESULT_DOUBLE;

	/* What was seen. */
	return bits;
}

/*
 * Records that the instruction at pc gave a result of int32s that was no
 * int32.  A table that is none, and an instruction with no slot, are left.
 */
void
vm_jit_feedback_result(
	struct vm_jit_feedback *feedback,
	uint32_t pc)
{
	uint32_t place;

	/* The instruction's slot. */
	place = vm_jit_feedback_slot(feedback, pc);
	if (place == VM_JIT_FEEDBACK_NONE)
		return;

	/* The answer was a number no int32 holds. */
	feedback->slots[place].result_double = 1;
}

/* Gives how many operands an instruction records after its destination: 2, 1, or 0 for one that records none. */
static unsigned
feedback_operands(
	uint32_t opcode)
{
	/* The instructions the optimizing compiler takes typed operations for. */
	switch (opcode) {
	case VM_OP_ADD:
	case VM_OP_SUB:
	case VM_OP_MUL:
	case VM_OP_DIV:
	case VM_OP_MOD:
	case VM_OP_BIT_AND:
	case VM_OP_BIT_OR:
	case VM_OP_BIT_XOR:
	case VM_OP_SHL:
	case VM_OP_SAR:
	case VM_OP_SHR:
	case VM_OP_LESS:
	case VM_OP_LESS_EQ:
	case VM_OP_GREATER:
	case VM_OP_GREATER_EQ:
	case VM_OP_STRICT_EQ:
	case VM_OP_LOOSE_EQ:
		return 2U;
	case VM_OP_INC:
	case VM_OP_DEC:
	case VM_OP_NEG:
	case VM_OP_BIT_NOT:
		return 1U;
	default:
		break;
	}
	return 0;
}

/* Records the kind of one operand's value. */
static void
feedback_note_value(
	struct vm_jit_fb_arith *slot,
	vm_value value)
{
	int int32;
	int number;

	/* An int32. */
	int32 = vm_value_is_int32(value);
	if (int32) {
		slot->int32 = 1;
		return;
	}

	/* Another number, else no number at all. */
	number = vm_value_is_number(value);
	if (number) {
		slot->double_ = 1;
	} else {
		slot->other = 1;
	}
}
