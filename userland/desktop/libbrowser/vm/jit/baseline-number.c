/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's templates of numbers: the arithmetic, the bitwise
 * operators, the comparisons and the truth of a value.  Each does what
 * interpreter_loop does for the instruction; baseline.h says what every
 * template keeps.
 *
 * An instruction that gives a boolean which a conditional jump takes next
 * goes straight where the jump would (jit_bl_result_ways).
 *
 * Two int32s come first in every template that takes them, for most numbers
 * of a program are.  An int32 that a sum leaves the range of goes on with the
 * doubles, which hold it exactly.  The operands are in T0 and T1 from the
 * frame, and stay there as long as another case may read them: a path that
 * fails has written nothing.
 *
 * A unit that records its numbers (feedback.h) writes on each path what the
 * operands were (jit_bl_note).  The record is of the path, so a mixed pair
 * of an int32 and a double is one of doubles there, where the functions'
 * record (feedback.c) says both.  A path where int32s meet the doubles is
 * kept apart where the record would tell them apart.
 */

#include "vm/jit/baseline.h"
#include "vm/bytecode.h"
#include "vm/internal.h"

#include <stddef.h>
#include <stdint.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/* undefined and null but for the one bit in which they differ, which the mask takes away; and the same of false and true. */
#define JIT_BL_NULLISH_MASK	(-9)
#define JIT_BL_NULLISH		2
#define JIT_BL_BOOLEAN_MASK	(-2)
#define JIT_BL_BOOLEAN		6

/*
 * Every constant's bits are below this, and no cell, int32 or double has bits
 * below it.  A constant added below it needs vm_jit_bl_truth (which takes all
 * of them but true and the empty value as false) and jit_bl_strict_other
 * (which compares them by their bits) looked at again.
 */
#define JIT_BL_CONSTANT_LIMIT	16

/* The words of a conditional jump: its opcode, the register it reads and the offset it jumps by. */
#define JIT_BL_JUMP_IF_WORDS	3U

/* The masks tell the constants from every other value only while these are their bits. */
_Static_assert(((int64_t)VM_VALUE_UNDEFINED & JIT_BL_NULLISH_MASK) == JIT_BL_NULLISH, "undefined is nullish");
_Static_assert(((int64_t)VM_VALUE_NULL & JIT_BL_NULLISH_MASK) == JIT_BL_NULLISH, "null is nullish");
_Static_assert(((int64_t)VM_VALUE_FALSE & JIT_BL_BOOLEAN_MASK) == JIT_BL_BOOLEAN, "false is a boolean");
_Static_assert(((int64_t)VM_VALUE_TRUE & JIT_BL_BOOLEAN_MASK) == JIT_BL_BOOLEAN, "true is a boolean");

/* The constants are the only values below the limit, and the empty one is 0, which a subtraction of 1 moves above it. */
_Static_assert(VM_VALUE_EMPTY == 0 &&
    VM_VALUE_NULL < JIT_BL_CONSTANT_LIMIT &&
    VM_VALUE_FALSE < JIT_BL_CONSTANT_LIMIT &&
    VM_VALUE_TRUE < JIT_BL_CONSTANT_LIMIT &&
    VM_VALUE_UNDEFINED < JIT_BL_CONSTANT_LIMIT, "the constants are below the limit");

/* A cell's address is not 0 and is a multiple of the cells' alignment, so it is not below the limit. */
_Static_assert(JIT_BL_CONSTANT_LIMIT <= VM_CELL_ALIGN, "no cell's address is below the limit");

/* The tag is the top bits and nothing else, so a value is an int32 exactly when it is not below the tag. */
_Static_assert(((~VM_VALUE_INT32_TAG + 1) & ~VM_VALUE_INT32_TAG) == 0, "the int32 tag is the top bits");

/* An operation on two registers or two doubles, and one that branches on an overflow. */
typedef void (*jit_bl_whole_op)(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
typedef void (*jit_bl_double_op)(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a, enum vm_masm_freg b);

/* Where the two results of a boolean instruction go once the boolean is written (when_false may be VM_MASM_NO_LABEL, which falls through). */
struct jit_bl_ways {
	vm_masm_label when_true;
	vm_masm_label when_false;
};

static void jit_bl_sum(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_product(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_modulo(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_bitwise(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_relation(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_increment(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_to_number(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_negate(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_complement(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_strict_eq(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_strict_other(struct vm_jit_bl *bl, vm_masm_label is_true, vm_masm_label is_false);
static void jit_bl_loose_eq(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_not(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_is_nullish(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_int32s(struct vm_jit_bl *bl, vm_masm_label others);
static void jit_bl_to_double(struct vm_jit_bl *bl, enum vm_masm_freg dst, enum vm_masm_reg value, enum vm_masm_reg scratch, vm_masm_label other);
static void jit_bl_box_number(struct vm_jit_bl *bl, enum vm_masm_reg dst, enum vm_masm_freg src, uint32_t feedback);
static void jit_bl_result_ways(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, vm_masm_label done, struct jit_bl_ways *ways);
static void jit_bl_booleans(struct vm_jit_bl *bl, uint32_t dst, const struct jit_bl_ways *ways, vm_masm_label is_true, vm_masm_label is_false);
static uint32_t jit_bl_place(const struct vm_jit_bl *bl, uint32_t pc, size_t field);
static void jit_bl_note(struct vm_jit_bl *bl, uint32_t place, enum vm_masm_reg scratch);

/*
 * Writes the machine code of the instruction at pc, whose words begin at op:
 * VM_JIT_BL_DONE, or VM_JIT_BL_STEP, with nothing written, for one that is
 * not of this group.
 */
int
vm_jit_bl_number(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	/* Each instruction. */
	switch (op[0]) {
	case VM_OP_ADD:
	case VM_OP_SUB:
		jit_bl_sum(bl, pc, op);
		break;
	case VM_OP_MUL:
	case VM_OP_DIV:
		jit_bl_product(bl, pc, op);
		break;
	case VM_OP_MOD:
		jit_bl_modulo(bl, pc, op);
		break;
	case VM_OP_BIT_AND:
	case VM_OP_BIT_OR:
	case VM_OP_BIT_XOR:
	case VM_OP_SHL:
	case VM_OP_SAR:
	case VM_OP_SHR:
		jit_bl_bitwise(bl, pc, op);
		break;
	case VM_OP_LESS:
	case VM_OP_LESS_EQ:
	case VM_OP_GREATER:
	case VM_OP_GREATER_EQ:
		jit_bl_relation(bl, pc, op);
		break;
	case VM_OP_INC:
	case VM_OP_DEC:
		jit_bl_increment(bl, pc, op);
		break;
	case VM_OP_TO_NUMBER:
	case VM_OP_TO_NUMERIC:
		jit_bl_to_number(bl, pc, op);
		break;
	case VM_OP_NEG:
		jit_bl_negate(bl, pc, op);
		break;
	case VM_OP_BIT_NOT:
		jit_bl_complement(bl, pc, op);
		break;
	case VM_OP_STRICT_EQ:
		jit_bl_strict_eq(bl, pc, op);
		break;
	case VM_OP_LOOSE_EQ:
		jit_bl_loose_eq(bl, pc, op);
		break;
	case VM_OP_NOT:
		jit_bl_not(bl, pc, op);
		break;
	case VM_OP_IS_NULLISH:
		jit_bl_is_nullish(bl, pc, op);
		break;
	default:
		return VM_JIT_BL_STEP;
	}

	/* The instruction is written. */
	return VM_JIT_BL_DONE;
}

/*
 * Writes the truth of the value in T0 (ToBoolean) as a jump to is_true, or
 * to is_false for a value that is false: every value has one, so there is no
 * other way out.
 *
 * The constants and the int32s are told here; a double, a cell and the empty
 * value are asked of vm_to_boolean, which cannot fail and makes nothing.  It
 * loses T1, and on the way to vm_to_boolean every temporary and every double
 * register.
 */
void
vm_jit_bl_truth(
	struct vm_jit_bl *bl,
	vm_masm_label is_true,
	vm_masm_label is_false)
{
	struct vm_masm_arg args[1];
	struct vm_masm *m;
	vm_masm_label others;

	/* true, which most conditions are. */
	m = &bl->masm;
	vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T0, (int32_t)VM_VALUE_TRUE, is_true);

	/* The other constants are false, undefined and null, which are all false; the empty value goes on to the general conversion. */
	vm_masm_addi(m, VM_MASM_T1, VM_MASM_T0, -1);
	vm_masm_branch_imm(m, VM_MASM_LTU, VM_MASM_T1, JIT_BL_CONSTANT_LIMIT - 1, is_false);

	/* Only an int32 is at or above the tag; its number is the low 32 bits. */
	others = vm_masm_label_new(m);
	vm_masm_branch(m, VM_MASM_LTU, VM_MASM_T0, VM_MASM_TAG, others);
	vm_masm_branch32_imm(m, VM_MASM_EQ, VM_MASM_T0, 0, is_false);
	vm_masm_jump(m, is_true);

	/* Any other value by the general conversion. */
	vm_masm_bind(m, others);
	args[0].kind = VM_MASM_ARG_REG;
	args[0].reg = VM_MASM_T0;
	args[0].value = 0;
	vm_jit_bl_helper_plain(bl, VM_JIT_C_TRUTH, 1U, args);
	vm_masm_branch32_imm(m, VM_MASM_EQ, VM_MASM_RET, 0, is_false);
	vm_masm_jump(m, is_true);
}

/* Writes ADD or SUB: two int32s, then two numbers; an addition of others takes the cold path. */
static void
jit_bl_sum(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm *m;
	vm_masm_label doubles;
	vm_masm_label overflow;
	vm_masm_label compute;
	vm_masm_label done;
	vm_masm_label other;
	vm_masm_label slow;
	uint32_t int32_place;
	uint32_t double_place;
	uint32_t result_place;

	/* Where the unit records what the operands were. */
	int32_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, int32));
	double_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, double_));
	result_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, result_double));

	/* The operands. */
	m = &bl->masm;
	doubles = vm_masm_label_new(m);
	done = vm_masm_label_new(m);
	slow = vm_jit_bl_slow(bl, pc);

	/* An overflow goes on with the doubles, but apart from them where the two are recorded apart. */
	overflow = doubles;
	compute = VM_MASM_NO_LABEL;
	if (result_place != VM_JIT_NO_FB) {
		overflow = vm_masm_label_new(m);
		compute = vm_masm_label_new(m);
	}
	other = slow;
	if (op[0] == VM_OP_ADD)
		other = vm_masm_label_new(m);
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_jit_bl_load(bl, VM_MASM_T1, op[3]);

	/* Two int32s whose sum or difference is one (its high half is 0, so the tag makes the value). */
	jit_bl_int32s(bl, doubles);
	jit_bl_note(bl, int32_place, VM_MASM_T2);
	if (op[0] == VM_OP_ADD) {
		vm_masm_add32_ovf(m, VM_MASM_T2, VM_MASM_T0, VM_MASM_T1, overflow);
	} else {
		vm_masm_sub32_ovf(m, VM_MASM_T2, VM_MASM_T0, VM_MASM_T1, overflow);
	}
	vm_masm_or(m, VM_MASM_T2, VM_MASM_T2, VM_MASM_TAG);
	vm_jit_bl_store(bl, VM_MASM_T2, op[1]);
	vm_masm_jump(m, done);

	/* The overflow of a unit that records: the int32s as doubles, past the doubles' record. */
	if (compute != VM_MASM_NO_LABEL) {
		vm_masm_bind(m, overflow);
		jit_bl_note(bl, result_place, VM_MASM_T2);
		vm_masm_fcvt_from_i32(m, VM_MASM_F0, VM_MASM_T0);
		vm_masm_fcvt_from_i32(m, VM_MASM_F1, VM_MASM_T1);
		vm_masm_jump(m, compute);
	}

	/* Two numbers, or two int32s whose result is none: a double holds that exactly, and boxes as the double it is. */
	vm_masm_bind(m, doubles);
	jit_bl_to_double(bl, VM_MASM_F0, VM_MASM_T0, VM_MASM_T2, other);
	jit_bl_to_double(bl, VM_MASM_F1, VM_MASM_T1, VM_MASM_T2, other);
	jit_bl_note(bl, double_place, VM_MASM_T2);

	/* The overflowed int32s of a unit that records join here, their doubles made. */
	if (compute != VM_MASM_NO_LABEL)
		vm_masm_bind(m, compute);
	if (op[0] == VM_OP_ADD) {
		vm_masm_fadd(m, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
	} else {
		vm_masm_fsub(m, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
	}
	jit_bl_box_number(bl, VM_MASM_T0, VM_MASM_F0, VM_JIT_NO_FB);
	vm_jit_bl_store(bl, VM_MASM_T0, op[1]);

	/* An addition whose operands are not both numbers. */
	if (op[0] == VM_OP_ADD) {
		vm_masm_jump(m, done);
		vm_masm_bind(m, other);
		vm_masm_jump(&bl->masm, slow);
	}

	/* The next instruction. */
	vm_masm_bind(m, done);
}

/* Writes MUL or DIV: two numbers as doubles, int32s too (as interpreter_loop computes them). */
static void
jit_bl_product(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm *m;
	jit_bl_double_op operation;
	vm_masm_label doubles;
	vm_masm_label done;
	vm_masm_label slow;
	uint32_t int32_place;
	uint32_t double_place;
	uint32_t result_place;

	/* The operation. */
	operation = vm_masm_fmul;
	if (op[0] == VM_OP_DIV)
		operation = vm_masm_fdiv;

	/* Where the unit records what the operands were. */
	int32_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, int32));
	double_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, double_));
	result_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, result_double));

	/* The operands. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_jit_bl_load(bl, VM_MASM_T1, op[3]);

	/* A unit that records takes two int32s apart, for their record and that of a result that is none. */
	done = VM_MASM_NO_LABEL;
	if (int32_place != VM_JIT_NO_FB) {
		doubles = vm_masm_label_new(m);
		done = vm_masm_label_new(m);
		jit_bl_int32s(bl, doubles);
		jit_bl_note(bl, int32_place, VM_MASM_T2);
		vm_masm_fcvt_from_i32(m, VM_MASM_F0, VM_MASM_T0);
		vm_masm_fcvt_from_i32(m, VM_MASM_F1, VM_MASM_T1);
		operation(m, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
		jit_bl_box_number(bl, VM_MASM_T0, VM_MASM_F0, result_place);
		vm_jit_bl_store(bl, VM_MASM_T0, op[1]);
		vm_masm_jump(m, done);
		vm_masm_bind(m, doubles);
	}

	/* Two numbers. */
	jit_bl_to_double(bl, VM_MASM_F0, VM_MASM_T0, VM_MASM_T2, slow);
	jit_bl_to_double(bl, VM_MASM_F1, VM_MASM_T1, VM_MASM_T2, slow);
	jit_bl_note(bl, double_place, VM_MASM_T2);

	/* The result. */
	operation(m, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
	jit_bl_box_number(bl, VM_MASM_T0, VM_MASM_F0, VM_JIT_NO_FB);
	vm_jit_bl_store(bl, VM_MASM_T0, op[1]);

	/* Past the int32s' way. */
	if (done != VM_MASM_NO_LABEL)
		vm_masm_bind(m, done);
}

/* Writes MOD: an int32 that is not negative by a positive one, whose remainder is an int32 (and no -0). */
static void
jit_bl_modulo(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm *m;
	vm_masm_label slow;
	uint32_t int32_place;

	/* The operands, and what they must be. */
	m = &bl->masm;
	int32_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, int32));
	slow = vm_jit_bl_slow(bl, pc);
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_jit_bl_load(bl, VM_MASM_T1, op[3]);
	jit_bl_int32s(bl, slow);
	jit_bl_note(bl, int32_place, VM_MASM_T2);
	vm_masm_branch32_imm(m, VM_MASM_LTS, VM_MASM_T0, 0, slow);
	vm_masm_branch32_imm(m, VM_MASM_LES, VM_MASM_T1, 0, slow);

	/* The remainder. */
	vm_masm_srem32(m);
	vm_jit_bl_box_int32(bl, VM_MASM_T0, VM_MASM_T0);
	vm_jit_bl_store(bl, VM_MASM_T0, op[1]);
}

/* Writes a bitwise operator on two int32s (a shift counts by the low 5 bits of the right one). */
static void
jit_bl_bitwise(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm *m;
	jit_bl_whole_op operation;
	vm_masm_label negative;
	vm_masm_label done;
	vm_masm_label slow;
	uint32_t int32_place;
	uint32_t result_place;

	/* The operation. */
	switch (op[0]) {
	case VM_OP_BIT_AND:
		operation = vm_masm_and32;
		break;
	case VM_OP_BIT_OR:
		operation = vm_masm_or32;
		break;
	case VM_OP_BIT_XOR:
		operation = vm_masm_xor32;
		break;
	case VM_OP_SHL:
		operation = vm_masm_shl32;
		break;
	case VM_OP_SAR:
		operation = vm_masm_sar32;
		break;
	default:
		operation = vm_masm_shr32;
		break;
	}

	/* Where the unit records what the operands were. */
	int32_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, int32));
	result_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, result_double));

	/* The operands. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_jit_bl_load(bl, VM_MASM_T1, op[3]);
	jit_bl_int32s(bl, slow);
	jit_bl_note(bl, int32_place, VM_MASM_T2);

	/* The result; >>> of a negative number by nothing is no int32, which a unit that records says before the cold path. */
	operation(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
	negative = slow;
	if (op[0] == VM_OP_SHR) {
		if (result_place != VM_JIT_NO_FB)
			negative = vm_masm_label_new(m);
		vm_masm_branch32_imm(m, VM_MASM_LTS, VM_MASM_T0, 0, negative);
	}

	/* Its high half is 0, so the tag makes the value. */
	vm_masm_or(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_TAG);
	vm_jit_bl_store(bl, VM_MASM_T0, op[1]);

	/* The negative answer's record, then its cold path. */
	if (negative != slow) {
		done = vm_masm_label_new(m);
		vm_masm_jump(m, done);
		vm_masm_bind(m, negative);
		jit_bl_note(bl, result_place, VM_MASM_T2);
		vm_masm_jump(m, slow);
		vm_masm_bind(m, done);
	}
}

/* Writes a relation (<, <=, >, >=) of two numbers. */
static void
jit_bl_relation(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct jit_bl_ways ways;
	struct vm_masm *m;
	vm_masm_label done;
	vm_masm_label doubles;
	vm_masm_label is_true;
	vm_masm_label is_false;
	vm_masm_label slow;
	enum vm_masm_cond fails;
	enum vm_masm_fcond holds;
	uint32_t int32_place;
	uint32_t double_place;

	/* The relation of doubles, which a NaN makes false, and what two int32s are when it does not hold. */
	switch (op[0]) {
	case VM_OP_LESS:
		fails = VM_MASM_GES;
		holds = VM_MASM_FLT;
		break;
	case VM_OP_LESS_EQ:
		fails = VM_MASM_GTS;
		holds = VM_MASM_FLE;
		break;
	case VM_OP_GREATER:
		fails = VM_MASM_LES;
		holds = VM_MASM_FGT;
		break;
	default:
		fails = VM_MASM_LTS;
		holds = VM_MASM_FGE;
		break;
	}

	/* The places in the template. */
	m = &bl->masm;
	done = vm_masm_label_new(m);
	doubles = vm_masm_label_new(m);
	is_true = vm_masm_label_new(m);
	is_false = vm_masm_label_new(m);
	slow = vm_jit_bl_slow(bl, pc);

	/* Where both results go. */
	jit_bl_result_ways(bl, pc, op, done, &ways);

	/* Where the unit records what the operands were. */
	int32_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, int32));
	double_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, double_));

	/* Two int32s. */
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_jit_bl_load(bl, VM_MASM_T1, op[3]);
	jit_bl_int32s(bl, doubles);
	jit_bl_note(bl, int32_place, VM_MASM_T2);
	vm_masm_branch32(m, fails, VM_MASM_T0, VM_MASM_T1, is_false);
	jit_bl_booleans(bl, op[1], &ways, is_true, is_false);

	/* Two numbers. */
	vm_masm_bind(m, doubles);
	jit_bl_to_double(bl, VM_MASM_F0, VM_MASM_T0, VM_MASM_T2, slow);
	jit_bl_to_double(bl, VM_MASM_F1, VM_MASM_T1, VM_MASM_T2, slow);
	jit_bl_note(bl, double_place, VM_MASM_T2);
	vm_masm_fbranch(m, holds, VM_MASM_F0, VM_MASM_F1, is_true);
	vm_masm_jump(m, is_false);

	/* The next instruction. */
	vm_masm_bind(m, done);
}

/* Writes INC or DEC of a number. */
static void
jit_bl_increment(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm *m;
	vm_masm_label doubles;
	vm_masm_label overflow;
	vm_masm_label compute;
	vm_masm_label done;
	vm_masm_label slow;
	uint32_t int32_place;
	uint32_t double_place;
	uint32_t result_place;
	int32_t one;

	/* The number that is added to an int32. */
	one = 1;
	if (op[0] == VM_OP_DEC)
		one = -1;

	/* Where the unit records what the operand was. */
	int32_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, int32));
	double_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, double_));
	result_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, result_double));

	/* The places in the template. */
	m = &bl->masm;
	doubles = vm_masm_label_new(m);
	done = vm_masm_label_new(m);
	slow = vm_jit_bl_slow(bl, pc);

	/* An int32 at its limit goes on with the doubles, but apart from them where the two are recorded apart. */
	overflow = doubles;
	compute = VM_MASM_NO_LABEL;
	if (result_place != VM_JIT_NO_FB) {
		overflow = vm_masm_label_new(m);
		compute = vm_masm_label_new(m);
	}

	/* An int32 away from its limit (the sum's high half is 0, so the tag makes the value). */
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_masm_branch(m, VM_MASM_LTU, VM_MASM_T0, VM_MASM_TAG, doubles);
	jit_bl_note(bl, int32_place, VM_MASM_T2);
	vm_masm_add32i_ovf(m, VM_MASM_T1, VM_MASM_T0, one, overflow);
	vm_masm_or(m, VM_MASM_T1, VM_MASM_T1, VM_MASM_TAG);
	vm_jit_bl_store(bl, VM_MASM_T1, op[1]);
	vm_masm_jump(m, done);

	/* The int32 at its limit of a unit that records: as a double, past the doubles' record. */
	if (compute != VM_MASM_NO_LABEL) {
		vm_masm_bind(m, overflow);
		jit_bl_note(bl, result_place, VM_MASM_T2);
		vm_masm_fcvt_from_i32(m, VM_MASM_F0, VM_MASM_T0);
		vm_masm_jump(m, compute);
	}

	/* A double, or an int32 at its limit. */
	vm_masm_bind(m, doubles);
	jit_bl_to_double(bl, VM_MASM_F0, VM_MASM_T0, VM_MASM_T2, slow);
	jit_bl_note(bl, double_place, VM_MASM_T2);

	/* The int32 at its limit of a unit that records joins here, its double made. */
	if (compute != VM_MASM_NO_LABEL)
		vm_masm_bind(m, compute);
	vm_masm_fload_const(m, VM_MASM_F1, VM_JIT_K_ONE_D);
	if (op[0] == VM_OP_INC) {
		vm_masm_fadd(m, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
	} else {
		vm_masm_fsub(m, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
	}
	jit_bl_box_number(bl, VM_MASM_T0, VM_MASM_F0, VM_JIT_NO_FB);
	vm_jit_bl_store(bl, VM_MASM_T0, op[1]);

	/* The next instruction. */
	vm_masm_bind(m, done);
}

/* Writes TO_NUMBER or TO_NUMERIC of an int32, which is its own. */
static void
jit_bl_to_number(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm *m;
	vm_masm_label slow;

	/* The int32 as it is. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_masm_branch(m, VM_MASM_LTU, VM_MASM_T0, VM_MASM_TAG, slow);
	vm_jit_bl_store(bl, VM_MASM_T0, op[1]);
}

/* Writes NEG of a number as a double's: 0 gives -0, and the least int32 a double. */
static void
jit_bl_negate(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm *m;
	vm_masm_label doubles;
	vm_masm_label done;
	vm_masm_label slow;
	uint32_t int32_place;
	uint32_t double_place;
	uint32_t result_place;

	/* Where the unit records what the operand was. */
	int32_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, int32));
	double_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, double_));
	result_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, result_double));

	/* The operand. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);

	/* A unit that records takes an int32 apart, for its record and that of a result that is none. */
	done = VM_MASM_NO_LABEL;
	if (int32_place != VM_JIT_NO_FB) {
		doubles = vm_masm_label_new(m);
		done = vm_masm_label_new(m);
		vm_masm_branch(m, VM_MASM_LTU, VM_MASM_T0, VM_MASM_TAG, doubles);
		jit_bl_note(bl, int32_place, VM_MASM_T2);
		vm_masm_fcvt_from_i32(m, VM_MASM_F0, VM_MASM_T0);
		vm_masm_fneg(m, VM_MASM_F0, VM_MASM_F0);
		jit_bl_box_number(bl, VM_MASM_T0, VM_MASM_F0, result_place);
		vm_jit_bl_store(bl, VM_MASM_T0, op[1]);
		vm_masm_jump(m, done);
		vm_masm_bind(m, doubles);
	}

	/* The double, its sign turned over, and the value. */
	jit_bl_to_double(bl, VM_MASM_F0, VM_MASM_T0, VM_MASM_T2, slow);
	jit_bl_note(bl, double_place, VM_MASM_T2);
	vm_masm_fneg(m, VM_MASM_F0, VM_MASM_F0);
	jit_bl_box_number(bl, VM_MASM_T0, VM_MASM_F0, VM_JIT_NO_FB);
	vm_jit_bl_store(bl, VM_MASM_T0, op[1]);

	/* Past the int32's way. */
	if (done != VM_MASM_NO_LABEL)
		vm_masm_bind(m, done);
}

/* Writes BIT_NOT of an int32. */
static void
jit_bl_complement(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm *m;
	vm_masm_label slow;
	uint32_t int32_place;

	/* The complement, whose high half is 0, so the tag makes the value. */
	m = &bl->masm;
	int32_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, int32));
	slow = vm_jit_bl_slow(bl, pc);
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_masm_branch(m, VM_MASM_LTU, VM_MASM_T0, VM_MASM_TAG, slow);
	jit_bl_note(bl, int32_place, VM_MASM_T2);
	vm_masm_not32(m, VM_MASM_T0, VM_MASM_T0);
	vm_masm_or(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_TAG);
	vm_jit_bl_store(bl, VM_MASM_T0, op[1]);
}

/* Writes STRICT_EQ: two int32s by their bits, any other pair by jit_bl_strict_other. */
static void
jit_bl_strict_eq(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct jit_bl_ways ways;
	struct vm_masm *m;
	vm_masm_label done;
	vm_masm_label others;
	vm_masm_label is_true;
	vm_masm_label is_false;
	uint32_t int32_place;
	uint32_t other_place;

	/* The places in the template. */
	m = &bl->masm;
	done = vm_masm_label_new(m);
	others = vm_masm_label_new(m);
	is_true = vm_masm_label_new(m);
	is_false = vm_masm_label_new(m);
	jit_bl_result_ways(bl, pc, op, done, &ways);

	/* Where the unit records what the operands were. */
	int32_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, int32));
	other_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, other));

	/* Two int32s. */
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_jit_bl_load(bl, VM_MASM_T1, op[3]);
	jit_bl_int32s(bl, others);
	jit_bl_note(bl, int32_place, VM_MASM_T2);
	vm_masm_branch(m, VM_MASM_NE, VM_MASM_T0, VM_MASM_T1, is_false);
	jit_bl_booleans(bl, op[1], &ways, is_true, is_false);

	/* Any other pair: this template has no path for doubles apart, so two doubles are recorded as others too. */
	vm_masm_bind(m, others);
	jit_bl_note(bl, other_place, VM_MASM_T2);
	jit_bl_strict_other(bl, is_true, is_false);

	/* The next instruction. */
	vm_masm_bind(m, done);
}

/*
 * Writes the strict equality of the values in T0 and T1, which are not both
 * int32s, as a jump to is_true or to is_false.
 *
 * A constant (the empty value with them) is equal only to its own bits, which
 * is what vm_strict_equals comes to as well, so it is told here; anything else
 * is asked of vm_strict_equals, which cannot fail and makes nothing.  Two
 * cells are never told apart here.
 */
static void
jit_bl_strict_other(
	struct vm_jit_bl *bl,
	vm_masm_label is_true,
	vm_masm_label is_false)
{
	struct vm_masm_arg args[2];
	struct vm_masm *m;
	vm_masm_label bits;
	vm_masm_label general;

	/* A constant on either side: the bits decide. */
	m = &bl->masm;
	bits = vm_masm_label_new(m);
	general = vm_masm_label_new(m);
	vm_masm_branch_imm(m, VM_MASM_LTU, VM_MASM_T1, JIT_BL_CONSTANT_LIMIT, bits);
	vm_masm_branch_imm(m, VM_MASM_GEU, VM_MASM_T0, JIT_BL_CONSTANT_LIMIT, general);
	vm_masm_bind(m, bits);
	vm_masm_branch(m, VM_MASM_EQ, VM_MASM_T0, VM_MASM_T1, is_true);
	vm_masm_jump(m, is_false);

	/* The general comparison. */
	vm_masm_bind(m, general);
	args[0].kind = VM_MASM_ARG_REG;
	args[0].reg = VM_MASM_T0;
	args[0].value = 0;
	args[1].kind = VM_MASM_ARG_REG;
	args[1].reg = VM_MASM_T1;
	args[1].value = 0;
	vm_jit_bl_helper_plain(bl, VM_JIT_C_STRICT_EQ, 2U, args);
	vm_masm_branch32_imm(m, VM_MASM_NE, VM_MASM_RET, 0, is_true);
	vm_masm_jump(m, is_false);
}

/*
 * Writes LOOSE_EQ of the values that need no conversion, the ones
 * interpreter_loose tells: two numbers, undefined and null with each other,
 * one of them with a number or a boolean, and two booleans.  Any others go to
 * the cold path, where the instruction's own function compares them.
 */
static void
jit_bl_loose_eq(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct jit_bl_ways ways;
	struct vm_masm *m;
	vm_masm_label done;
	vm_masm_label numbers;
	vm_masm_label left_other;
	vm_masm_label right_other;
	vm_masm_label left_plain;
	vm_masm_label booleans;
	vm_masm_label is_true;
	vm_masm_label is_false;
	vm_masm_label slow;
	uint32_t int32_place;
	uint32_t double_place;
	uint32_t other_place;

	/* Where the unit records what the operands were. */
	int32_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, int32));
	double_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, double_));
	other_place = jit_bl_place(bl, pc, offsetof(struct vm_jit_fb_arith, other));

	/* The places in the template. */
	m = &bl->masm;
	done = vm_masm_label_new(m);
	numbers = vm_masm_label_new(m);
	left_other = vm_masm_label_new(m);
	right_other = vm_masm_label_new(m);
	left_plain = vm_masm_label_new(m);
	booleans = vm_masm_label_new(m);
	is_true = vm_masm_label_new(m);
	is_false = vm_masm_label_new(m);
	slow = vm_jit_bl_slow(bl, pc);
	jit_bl_result_ways(bl, pc, op, done, &ways);

	/* Two int32s by their bits. */
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_jit_bl_load(bl, VM_MASM_T1, op[3]);
	jit_bl_int32s(bl, numbers);
	jit_bl_note(bl, int32_place, VM_MASM_T2);
	vm_masm_branch(m, VM_MASM_NE, VM_MASM_T0, VM_MASM_T1, is_false);
	jit_bl_booleans(bl, op[1], &ways, is_true, is_false);

	/* Two numbers by their values. */
	vm_masm_bind(m, numbers);
	jit_bl_to_double(bl, VM_MASM_F0, VM_MASM_T0, VM_MASM_T2, left_other);
	jit_bl_to_double(bl, VM_MASM_F1, VM_MASM_T1, VM_MASM_T2, right_other);
	jit_bl_note(bl, double_place, VM_MASM_T2);
	vm_masm_fbranch(m, VM_MASM_FEQ, VM_MASM_F0, VM_MASM_F1, is_true);
	vm_masm_jump(m, is_false);

	/* undefined or null on the left: equal to either of them, and to no number or boolean. */
	vm_masm_bind(m, left_other);
	jit_bl_note(bl, other_place, VM_MASM_T2);
	vm_masm_andi(m, VM_MASM_T2, VM_MASM_T0, JIT_BL_NULLISH_MASK);
	vm_masm_branch_imm(m, VM_MASM_NE, VM_MASM_T2, JIT_BL_NULLISH, left_plain);
	vm_masm_andi(m, VM_MASM_T2, VM_MASM_T1, JIT_BL_NULLISH_MASK);
	vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T2, JIT_BL_NULLISH, is_true);
	vm_masm_andi(m, VM_MASM_T2, VM_MASM_T1, JIT_BL_BOOLEAN_MASK);
	vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T2, JIT_BL_BOOLEAN, is_false);
	vm_masm_and(m, VM_MASM_T2, VM_MASM_T1, VM_MASM_TAG);
	vm_masm_branch_imm(m, VM_MASM_NE, VM_MASM_T2, 0, is_false);
	vm_masm_jump(m, slow);

	/* A boolean on the left, beside another or beside undefined or null; a boolean beside a number converts. */
	vm_masm_bind(m, left_plain);
	vm_masm_andi(m, VM_MASM_T2, VM_MASM_T0, JIT_BL_BOOLEAN_MASK);
	vm_masm_branch_imm(m, VM_MASM_NE, VM_MASM_T2, JIT_BL_BOOLEAN, slow);
	vm_masm_andi(m, VM_MASM_T2, VM_MASM_T1, JIT_BL_BOOLEAN_MASK);
	vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T2, JIT_BL_BOOLEAN, booleans);

	/* A number or a boolean on the left, which undefined or null on the right does not equal. */
	vm_masm_bind(m, right_other);
	jit_bl_note(bl, other_place, VM_MASM_T2);
	vm_masm_andi(m, VM_MASM_T2, VM_MASM_T1, JIT_BL_NULLISH_MASK);
	vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T2, JIT_BL_NULLISH, is_false);
	vm_masm_jump(m, slow);

	/* Two booleans by their bits. */
	vm_masm_bind(m, booleans);
	vm_masm_branch(m, VM_MASM_EQ, VM_MASM_T0, VM_MASM_T1, is_true);
	vm_masm_jump(m, is_false);

	/* The next instruction. */
	vm_masm_bind(m, done);
}

/* Writes NOT: false for a value whose truth is true, else true. */
static void
jit_bl_not(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct jit_bl_ways ways;
	struct vm_masm *m;
	vm_masm_label done;
	vm_masm_label is_true;
	vm_masm_label is_false;

	/* The value's truth. */
	m = &bl->masm;
	done = vm_masm_label_new(m);
	is_true = vm_masm_label_new(m);
	is_false = vm_masm_label_new(m);
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_jit_bl_truth(bl, is_false, is_true);

	/* The other boolean; false falls through to the next instruction unless a jump takes it. */
	jit_bl_result_ways(bl, pc, op, done, &ways);
	if (ways.when_false == done)
		ways.when_false = VM_MASM_NO_LABEL;
	jit_bl_booleans(bl, op[1], &ways, is_true, is_false);
	vm_masm_bind(m, done);
}

/* Writes IS_NULLISH: undefined, null or the empty value (every other object is neither, whatever its truth). */
static void
jit_bl_is_nullish(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct jit_bl_ways ways;
	struct vm_masm *m;
	vm_masm_label done;
	vm_masm_label is_true;
	vm_masm_label is_false;

	/* The three constants. */
	m = &bl->masm;
	done = vm_masm_label_new(m);
	is_true = vm_masm_label_new(m);
	is_false = vm_masm_label_new(m);
	vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
	vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T0, (int32_t)VM_VALUE_EMPTY, is_true);
	vm_masm_andi(m, VM_MASM_T1, VM_MASM_T0, JIT_BL_NULLISH_MASK);
	vm_masm_branch_imm(m, VM_MASM_NE, VM_MASM_T1, JIT_BL_NULLISH, is_false);

	/* The boolean; false falls through to the next instruction unless a jump takes it. */
	jit_bl_result_ways(bl, pc, op, done, &ways);
	if (ways.when_false == done)
		ways.when_false = VM_MASM_NO_LABEL;
	jit_bl_booleans(bl, op[1], &ways, is_true, is_false);
	vm_masm_bind(m, done);
}

/* Writes a branch to others unless T0 and T1 are both int32s (vm_value_is_int32: the bits the two share are not below the tag), losing T2. */
static void
jit_bl_int32s(
	struct vm_jit_bl *bl,
	vm_masm_label others)
{
	/* The bits the two have in common. */
	vm_masm_and(&bl->masm, VM_MASM_T2, VM_MASM_T0, VM_MASM_T1);
	vm_masm_branch(&bl->masm, VM_MASM_LTU, VM_MASM_T2, VM_MASM_TAG, others);
}

/* Writes the double of a number's value into dst, or a branch to other for a value that is no number, losing scratch. */
static void
jit_bl_to_double(
	struct vm_jit_bl *bl,
	enum vm_masm_freg dst,
	enum vm_masm_reg value,
	enum vm_masm_reg scratch,
	vm_masm_label other)
{
	struct vm_masm *m;
	vm_masm_label is_double;
	vm_masm_label done;

	/* A number has a bit of the tag, and an int32 all of them. */
	m = &bl->masm;
	is_double = vm_masm_label_new(m);
	done = vm_masm_label_new(m);
	vm_masm_and(m, scratch, value, VM_MASM_TAG);
	vm_masm_branch_imm(m, VM_MASM_EQ, scratch, 0, other);
	vm_masm_branch(m, VM_MASM_LTU, value, VM_MASM_TAG, is_double);

	/* An int32's. */
	vm_masm_fcvt_from_i32(m, dst, value);
	vm_masm_jump(m, done);

	/* A double's own. */
	vm_masm_bind(m, is_double);
	vm_jit_bl_unbox_double(bl, dst, value, scratch);
	vm_masm_bind(m, done);
}

/*
 * Writes the value of the double in src into dst, bit for bit what
 * vm_value_number gives, losing T2, F2 and what dst held: an int32 when the
 * double is one's, a NaN as the one NaN, and any other as itself.  A result
 * that is no int32 is recorded at feedback (jit_bl_place, VM_JIT_NO_FB
 * for none), with dst as the record's scratch.
 *
 * The double is made an int32 and that a double again: whatever int32 the
 * machine makes of one out of range or of a NaN, it is not equal to it, so
 * the range needs no comparison of its own.
 */
static void
jit_bl_box_number(
	struct vm_jit_bl *bl,
	enum vm_masm_reg dst,
	enum vm_masm_freg src,
	uint32_t feedback)
{
	struct vm_masm *m;
	vm_masm_label is_double;
	vm_masm_label is_int32;
	vm_masm_label not_number;
	vm_masm_label done;

	/* An int32's double, unless it is a zero. */
	m = &bl->masm;
	is_double = vm_masm_label_new(m);
	is_int32 = vm_masm_label_new(m);
	not_number = vm_masm_label_new(m);
	done = vm_masm_label_new(m);
	vm_masm_fcvt_to_i32(m, VM_MASM_T2, src);
	vm_masm_fcvt_from_i32(m, VM_MASM_F2, VM_MASM_T2);
	vm_masm_fbranch(m, VM_MASM_FNE, VM_MASM_F2, src, is_double);
	vm_masm_branch32_imm(m, VM_MASM_NE, VM_MASM_T2, 0, is_int32);

	/* A zero with its sign is a double. */
	vm_masm_fmov_to(m, dst, src);
	vm_masm_branch_imm(m, VM_MASM_LTS, dst, 0, is_double);

	/* The int32's value. */
	vm_masm_bind(m, is_int32);
	vm_jit_bl_box_int32(bl, dst, VM_MASM_T2);
	vm_masm_jump(m, done);

	/* The one NaN, whichever the operation gave. */
	vm_masm_bind(m, not_number);
	vm_masm_load64(m, dst, VM_MASM_CONSTS, (int32_t)(VM_JIT_K_NAN_VALUE * 8U));
	vm_masm_jump(m, done);

	/* Any other double. */
	vm_masm_bind(m, is_double);
	jit_bl_note(bl, feedback, dst);
	vm_masm_fbranch(m, VM_MASM_FUNORD, src, src, not_number);
	vm_jit_bl_box_double(bl, dst, src);
	vm_masm_bind(m, done);
}

/*
 * Gives where the boolean that the instruction at pc writes into its first
 * operand's register goes: to done, for the next instruction, or the ways of
 * a conditional jump on that register when one comes next.  The boolean is
 * written first (it may be read later), and the jump's own machine code is
 * there for the entries that begin at it.  With bl->no_fuse set it always
 * goes to the next instruction.
 */
static void
jit_bl_result_ways(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	vm_masm_label done,
	struct jit_bl_ways *ways)
{
	vm_masm_label taken;
	vm_masm_label stays;
	uint32_t words;

	/* The next instruction, unless it is a conditional jump on this result, with something after it. */
	ways->when_true = done;
	ways->when_false = done;
	if (bl->no_fuse != 0U)
		return;
	words = 1U + vm_opcodes[op[0]].operand_count;
	if (bl->word_count - pc <= words + JIT_BL_JUMP_IF_WORDS)
		return;
	if (op[words] != VM_OP_JUMP_IF_FALSE &&
	    op[words] != VM_OP_JUMP_IF_TRUE)
		return;
	if (1U + vm_opcodes[op[words]].operand_count != JIT_BL_JUMP_IF_WORDS)
		return;
	if (op[words + 1U] != op[1])
		return;

	/* The head the jump names, and the one after it. */
	taken = bl->heads[pc + words + op[words + 2U]];
	stays = bl->heads[pc + words + JIT_BL_JUMP_IF_WORDS];
	ways->when_true = taken;
	ways->when_false = stays;
	if (op[words] == VM_OP_JUMP_IF_FALSE) {
		ways->when_true = stays;
		ways->when_false = taken;
	}
}

/*
 * Writes the two ends of a comparison: true into the frame's register dst,
 * for what falls through and what branches to is_true, then false for
 * is_false, each going on by its way.
 */
static void
jit_bl_booleans(
	struct vm_jit_bl *bl,
	uint32_t dst,
	const struct jit_bl_ways *ways,
	vm_masm_label is_true,
	vm_masm_label is_false)
{
	struct vm_masm *m;

	/* true. */
	m = &bl->masm;
	vm_masm_bind(m, is_true);
	vm_masm_mov_imm32(m, VM_MASM_T2, (int32_t)VM_VALUE_TRUE);
	vm_jit_bl_store(bl, VM_MASM_T2, dst);
	vm_masm_jump(m, ways->when_true);

	/* false. */
	vm_masm_bind(m, is_false);
	vm_masm_mov_imm32(m, VM_MASM_T2, (int32_t)VM_VALUE_FALSE);
	vm_jit_bl_store(bl, VM_MASM_T2, dst);
	if (ways->when_false != VM_MASM_NO_LABEL)
		vm_masm_jump(m, ways->when_false);
}

/*
 * Gives the place, from the first slot of the unit's type feedback, of a
 * field (offsetof in struct vm_jit_fb_arith) of the slot of the instruction
 * at pc, or VM_JIT_NO_FB when the code records nothing there.  Every record
 * the machine code writes is found by this and written by jit_bl_note.
 */
static uint32_t
jit_bl_place(
	const struct vm_jit_bl *bl,
	uint32_t pc,
	size_t field)
{
	uint32_t slot;
	uint32_t place;

	/* The instruction's slot, which a unit with no table has none of. */
	slot = vm_jit_feedback_slot(bl->feedback, pc);
	if (slot == VM_JIT_FEEDBACK_NONE)
		return VM_JIT_NO_FB;

	/* The field in it (the most slots a unit has is its words, so this stays in a displacement). */
	place = slot * (uint32_t)sizeof(struct vm_jit_fb_arith) + (uint32_t)field;
	return place;
}

/*
 * Writes 1 into a place of the type feedback: the address of its slots comes
 * from the unit's constant table (scratch holds it and is lost).  Nothing is
 * written for VM_JIT_NO_FB.
 */
static void
jit_bl_note(
	struct vm_jit_bl *bl,
	uint32_t place,
	enum vm_masm_reg scratch)
{
	/* Nothing to record. */
	if (place == VM_JIT_NO_FB)
		return;

	/* The slots' address, then the byte. */
	vm_masm_load64(&bl->masm, scratch, VM_MASM_CONSTS, (int32_t)(VM_JIT_K_FEEDBACK * 8U));
	vm_masm_store8_imm(&bl->masm, scratch, (int32_t)place, 1U);
}

#endif
