/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The type feedback of numbers: what each instruction of a code unit that
 * works on numbers was seen to work on, for the optimizing compiler to
 * choose its typed operations by.
 *
 * The record is a byte for each kind, stored as 1 and never read by the
 * machine code.  The baseline compiler writes the bytes on the paths of its
 * templates (only in mode 2), the instructions' own functions of such a unit
 * write them from their operands before they run, the dispatcher writes them
 * for an instruction the code left to the step, and a version's exit writes
 * result_double when an operation gave no int32.  An instruction that never
 * ran has all its bytes 0.  A version is made from a copy of the record taken
 * when its graph is built.
 *
 * The table belongs to the unit's state of the compilers (struct
 * vm_jit_code's feedback) and is made when the unit is first compiled with
 * it.  A flush that drops the machine code and a compile of it again keep the
 * table and what it recorded; only the unit's finalize frees it
 * (vm_jit_code_free).  The machine code holds no address of it but the one
 * in the unit's constant table (VM_JIT_K_FEEDBACK), and the table holds no
 * address of a cell.
 */

#ifndef KEILAND_BROWSER_VM_JIT_FEEDBACK_H
#define KEILAND_BROWSER_VM_JIT_FEEDBACK_H

#include <stdint.h>

struct interpreter;
struct vm_code;

/* The form of the table that its readers take. */
#define VM_JIT_FEEDBACK_VERSION	1U

/* The slot of a word at which no instruction that records its numbers begins. */
#define VM_JIT_FEEDBACK_NONE	UINT32_MAX

/*
 * What one instruction's operands and result were seen to be: the arithmetic,
 * the bitwise operators, the comparisons, INC, DEC, NEG and BIT_NOT have one
 * slot each.  string and overflow are not written yet: a string is recorded
 * as other, and an overflow as result_double.
 *
 * A record by a template is of the path the operands took, not of each of
 * them: an int32 beside a double on a template's number path sets double_
 * alone, where the instruction's own function and the step set int32 too.
 * STRICT_EQ's template has no path for doubles, so it records every pair but
 * two int32s as other.
 */
struct vm_jit_fb_arith {
	uint8_t int32;			/* an operand was an int32 */
	uint8_t double_;		/* an operand was a number that is no int32 */
	uint8_t string;			/* not written */
	uint8_t other;			/* an operand was no number (and STRICT_EQ's template: not two int32s) */
	uint8_t overflow;		/* not written */
	uint8_t result_double;		/* int32 operands whose result was no int32 (MOD's -0 and NaN are not written by a template; a version's exit writes it too) */
	uint8_t reserved[2];
};

/* The table of one code unit: a slot for each instruction that records, found by the offset of its head. */
struct vm_jit_feedback {
	uint32_t version;		/* VM_JIT_FEEDBACK_VERSION */
	uint32_t count;			/* slots */
	uint32_t word_count;		/* entries of index, as the unit's words */
	uint32_t *index;		/* the slot of the instruction at a word, VM_JIT_FEEDBACK_NONE for none */
	struct vm_jit_fb_arith *slots;	/* count slots, in the order of the instructions */
};

/* The table's making and end (feedback.c). */
struct vm_jit_feedback *vm_jit_feedback_new(const struct vm_code *code);
void vm_jit_feedback_free(struct vm_jit_feedback *feedback);

/* The slot of the instruction at pc, or VM_JIT_FEEDBACK_NONE (feedback.c). */
uint32_t vm_jit_feedback_slot(const struct vm_jit_feedback *feedback, uint32_t pc);

/* Records what the operands of the instruction at run->pc are in the running frame, before it runs (feedback.c). */
void vm_jit_feedback_note(struct interpreter *run);

/*
 * Copies what each instruction of the unit was seen to work on into seen
 * (word_count entries), as VM_JIT_IR_SEEN_* bits (ir.h): 0 for a word with no
 * slot and for an instruction that never ran (feedback.c).
 */
void vm_jit_feedback_seen(const struct vm_jit_feedback *feedback, uint8_t *seen);

/* The same bits for the one instruction at pc (0 for a table that is none) (feedback.c). */
uint32_t vm_jit_feedback_bits(const struct vm_jit_feedback *feedback, uint32_t pc);

/* Records that the instruction at pc gave a result of int32s that was no int32, when it has a slot (feedback.c). */
void vm_jit_feedback_result(struct vm_jit_feedback *feedback, uint32_t pc);

#endif
