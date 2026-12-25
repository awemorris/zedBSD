/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The typed operations of the optimizing compiler (the nodes of ir.h from
 * VM_JIT_IR_CHECK_INT32 on): the arithmetic on numbers and truths held as
 * they are, and the checks and boxes that take a value in and put it out.
 *
 * Each has one C function, which says what it means; the same as machine
 * code, where there is any, gives the same answer for every input.  Such a
 * function takes the operands' 64 bits and gives the result's: it
 * allocates, throws and runs nothing, reads no cell and writes only its
 * result.  It has one of two answers: done, or the operands are not its to
 * take and nothing is written, and then the caller does the instruction
 * another way.
 *
 * The 64 bits of a value, by its kind (enum vm_jit_ir_repr):
 *   VM_JIT_REPR_INT32	the low 32 bits are the number; the high ones may be
 *			anything, and no reader looks at them
 *   VM_JIT_REPR_DOUBLE	the double's IEEE bits, any NaN for a NaN
 *   VM_JIT_REPR_BOOL	the low 32 bits are 0 or 1; the high ones may be
 *			anything
 *   VM_JIT_REPR_BOXED	a vm_value
 */

#ifndef KEILAND_BROWSER_VM_JIT_TYPED_H
#define KEILAND_BROWSER_VM_JIT_TYPED_H

#include "vm/jit/abi.h"
#include "vm/jit/ir.h"
#include "vm/jit/masm.h"

#include <stdint.h>

struct vm_jit_bl;
struct vm_jit_config;

/* The number of the typed operations: the ops of ir.h from VM_JIT_IR_CHECK_INT32 to the last. */
#define VM_JIT_TYPED_COUNT	((uint32_t)(VM_JIT_IR_OP_COUNT - VM_JIT_IR_CHECK_INT32))

/* What a typed operation's function answers. */
#define VM_JIT_TYPED_DONE	0
#define VM_JIT_TYPED_LEAVES	1

/* What the exit of an operation that left adds to the type feedback of its instruction. */
#define VM_JIT_TYPED_NOTE_NONE		0U
#define VM_JIT_TYPED_NOTE_RESULT_DOUBLE	1U	/* the operands were int32s and the answer was a number that no int32 holds */

/* A typed operation: gives its result's 64 bits, or says that the operands are not its to take (nothing is written then).  An operation of one operand takes 0 as right. */
typedef int (VM_JIT_ABI *vm_jit_typed_function)(uint64_t left, uint64_t right, uint64_t *result);

/*
 * The same as machine code: written to run with the operands in left and
 * right (right is not set for an operation of one operand) and to put the
 * result in to, or to go to out when the operation leaves (out is
 * VM_MASM_NO_LABEL for one that never does).
 *
 * The function names only the registers it is given, never a register of its
 * own choice among them.  to is not left nor right; left and right keep their
 * values; it writes only to, VM_MASM_F0 and VM_MASM_F1, and uses no other
 * register: not VM_MASM_RET, VM_MASM_T3 to T5, VM_MASM_F2 or F3.  At out, to
 * holds nothing, and nothing is stored.  The high 32 bits of an INT32 or a
 * BOOL result may be anything, and those of an operand are not trusted
 * (zext32 before a comparison of 64 bits); a BOXED result is the whole
 * vm_value.  It calls no C function, reads no cell, allocates nothing and
 * leaves run->pc alone; a label it makes, it binds itself.
 */
typedef void (*vm_jit_typed_direct)(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);

/* One typed operation: what it takes and gives, and what does it.  A row of the table lives as long as the process. */
struct vm_jit_typed {
	const char *name;		/* the dump's */
	uint8_t operands;		/* 1 or 2 */
	uint8_t takes[2];		/* enum vm_jit_ir_repr of each, VM_JIT_REPR_NONE for one that is not taken */
	uint8_t gives;			/* enum vm_jit_ir_repr of the result */
	uint8_t leaves;			/* 1 when it may leave */
	uint8_t note;			/* VM_JIT_TYPED_NOTE_*: what its exit adds to the type feedback */
	vm_jit_typed_function function;	/* what the operation means */
};

/* The operation of a node's op, or NULL for a node that is no typed operation (typed.c). */
const struct vm_jit_typed *vm_jit_typed_op(uint32_t op);

/* The machine code of an operation, or NULL when there is none (typed-direct.c). */
vm_jit_typed_direct vm_jit_typed_direct_of(uint32_t op);

/* 1 when a version writes an operation as machine code: it has some, and config->opt_c does not take it (typed-direct.c). */
int vm_jit_typed_is_direct(const struct vm_jit_config *config, uint32_t op);

#endif
