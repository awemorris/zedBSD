/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The macro assembler's arm64 (AArch64) machine for the AAPCS64 (zedBSD).
 *
 * The fixed registers are callee-saved ones (RUN x19, REGS x20, CONSTS x21,
 * TAG x22), so they survive the C calls; the temporaries are caller-saved
 * (T0 to T5 are x9 to x14) and RET is x0, which is not another name of a
 * temporary.  x16 and x17 belong to this file: x16 holds a computed address,
 * an operand that does not fit an instruction or the address a call branches
 * to, x17 a displacement that is too far for one.  x18, the platform
 * register, is never used.  F0 to F3 are d0 to d3.  The ABI's argument
 * registers (x0 to x3) are named only in the call.
 *
 * The entry saves x29 and x30 as the frame a debugger walks, saves the four
 * fixed registers in pairs and keeps two scratch slots of 8 bytes at the
 * bottom of the native frame; every step moves the stack pointer by 16, so it
 * stays aligned to 16 bytes at every call the code makes.
 *
 * Every instruction is 4 bytes.  A conditional branch reaches 1 MiB each
 * way, which is the most code of one unit, so the cold paths need no island.
 */

#include "masm.h"

#include <errno.h>
#include <stdint.h>

#if VM_MASM_ARCH == VM_MASM_ARCH_ARM64

/*
 * The physical registers, by their numbers in the encodings; 31 is the stack
 * pointer or the zero register.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487), here and in every block below that names it.  Its
 * revision is not identified; the encodings were checked with LLVM 19.1.7's
 * disassembler.
 */
#define A64_X0		0U
#define A64_X3		3U
#define A64_X9		9U
#define A64_X10		10U
#define A64_X11		11U
#define A64_X12		12U
#define A64_X13		13U
#define A64_X14		14U
#define A64_X16		16U
#define A64_X17		17U
#define A64_X19		19U
#define A64_X20		20U
#define A64_X21		21U
#define A64_X22		22U
#define A64_X29		29U
#define A64_SP		31U
#define A64_ZR		31U

/* The sizes of an integer operation, as the sf bit of the encodings (bit 31). */
#define A64_W		0x00000000U
#define A64_X		0x80000000U

/* The two kinds of waiting place: a 19-bit and a 26-bit offset in instructions. */
#define A64_FIXUP_IMM19		1U
#define A64_FIXUP_IMM26		2U

/* The most machine code of one unit: what a conditional branch surely reaches across. */
#define A64_CODE_MAX		((size_t)1U * 1024U * 1024U)

/* The bytes of the scratch slots, at the bottom of the native frame. */
#define A64_SCRATCH_BYTES	(8U * VM_MASM_SCRATCH_SLOTS)

/* The entry's frame: x29 and x30, x19 to x22 and the scratch slots. */
#define A64_FRAME_BYTES		(3U * 16U + A64_SCRATCH_BYTES)

/*
 * The most locals and the entry's frame stay below a page; their bytes, and
 * the farthest local's offset, fit the 12 bits of an add immediate (and so of
 * a scaled load and store).
 */
_Static_assert(8U * VM_MASM_LOCALS_MAX + A64_FRAME_BYTES < 4096U, "the locals and an entry's frame fit a page");
_Static_assert(((8U * VM_MASM_LOCALS_MAX + 15U) & ~15U) <= 4095U, "the locals' bytes fit an immediate");
_Static_assert(VM_MASM_LOCAL_AT(VM_MASM_LOCALS_MAX - 1U) <= 4095U, "a local's offset fits an immediate");

/* The largest 12-bit unsigned immediate of an add or a subtraction. */
#define A64_IMM12_MAX		4095

/* The unsigned-offset form of a load or store, and its register-offset form, from its unscaled one. */
#define A64_FORM_UNSIGNED	0x01000000U
#define A64_FORM_REGISTER	0x00206800U

/* The register offset shifted by the size of the access (the S bit). */
#define A64_FORM_SHIFTED	0x00001000U

/*
 * The unscaled (LDUR, STUR) forms of the loads and stores, with rn, rt and the
 * imm9 field zero.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; Loads and stores, unscaled immediate: size at bits
 * 30-31, V at bit 26, opc at bits 22-23, imm9 at bit 12, rn at bit 5).
 */
#define A64_STURB		0x38000000U
#define A64_LDURB		0x38400000U
#define A64_STUR_W		0xb8000000U
#define A64_LDUR_W		0xb8400000U
#define A64_LDURSW		0xb8800000U
#define A64_STUR_X		0xf8000000U
#define A64_LDUR_X		0xf8400000U
#define A64_LDUR_D		0xfc400000U
#define A64_LDUR_S		0xbc400000U
#define A64_STUR_D		0xfc000000U

/*
 * The conditions of a branch, the low 4 bits of B.cond.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; Condition codes: EQ 0, NE 1, CS 2, CC 3, MI 4,
 * VS 6, HI 8, LS 9, GE 10, LT 11, GT 12, LE 13).
 */
#define A64_EQ		0U
#define A64_NE		1U
#define A64_CS		2U
#define A64_CC		3U
#define A64_MI		4U
#define A64_VS		6U
#define A64_HI		8U
#define A64_LS		9U
#define A64_GE		10U
#define A64_LT		11U
#define A64_GT		12U
#define A64_LE		13U

/* The physical register of each virtual one. */
static const unsigned char a64_registers[VM_MASM_REG_COUNT] = {
	A64_X19,	/* VM_MASM_RUN */
	A64_X20,	/* VM_MASM_REGS */
	A64_X21,	/* VM_MASM_CONSTS */
	A64_X22,	/* VM_MASM_TAG */
	A64_X9,		/* VM_MASM_T0 */
	A64_X10,	/* VM_MASM_T1 */
	A64_X11,	/* VM_MASM_T2 */
	A64_X12,	/* VM_MASM_T3 */
	A64_X13,	/* VM_MASM_T4 */
	A64_X14,	/* VM_MASM_T5 */
	A64_X0		/* VM_MASM_RET */
};

/* The condition of each integer comparison, after a subtraction of b from a that sets the flags. */
static const unsigned char a64_conditions[VM_MASM_COND_COUNT] = {
	A64_EQ,		/* VM_MASM_EQ */
	A64_NE,		/* VM_MASM_NE */
	A64_LT,		/* VM_MASM_LTS */
	A64_LE,		/* VM_MASM_LES */
	A64_GT,		/* VM_MASM_GTS */
	A64_GE,		/* VM_MASM_GES */
	A64_CC,		/* VM_MASM_LTU */
	A64_LS,		/* VM_MASM_LEU */
	A64_HI,		/* VM_MASM_GTU */
	A64_CS		/* VM_MASM_GEU */
};

/*
 * The condition of each comparison of doubles after FCMP, which gives N when
 * a is less, Z and C when equal, C when greater, and C and V when either is a
 * NaN.  So MI and LS are false with a NaN and serve as "less" and "less or
 * equal".
 */
static const unsigned char a64_fconditions[VM_MASM_FCOND_COUNT] = {
	A64_EQ,		/* VM_MASM_FEQ */
	A64_NE,		/* VM_MASM_FNE */
	A64_MI,		/* VM_MASM_FLT */
	A64_LS,		/* VM_MASM_FLE */
	A64_GT,		/* VM_MASM_FGT */
	A64_GE,		/* VM_MASM_FGE */
	A64_VS		/* VM_MASM_FUNORD */
};

/*
 * The opcode of each arithmetic operation of two singles, in the order of
 * enum vm_masm_arithmetic, with Rm at bit 16, Rn at bit 5.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; FADD, FSUB, FMUL and FDIV (scalar),
 * single-precision: 0x1e202800, 0x1e203800, 0x1e200800, 0x1e201800).
 */
static const uint32_t a64_single_opcodes[VM_MASM_ARITHMETIC_COUNT] = {
	0x1e202800U,	/* VM_MASM_FADD */
	0x1e203800U,	/* VM_MASM_FSUB */
	0x1e200800U,	/* VM_MASM_FMUL */
	0x1e201800U	/* VM_MASM_FDIV */
};

static unsigned a64_reg(struct vm_masm *m, enum vm_masm_reg reg);
static unsigned a64_freg(struct vm_masm *m, enum vm_masm_freg reg);
static void a64_emit(struct vm_masm *m, uint32_t word);
static void a64_three(struct vm_masm *m, uint32_t opcode, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
static void a64_mov_reg(struct vm_masm *m, uint32_t size, unsigned dst, unsigned src);
static void a64_mov_imm(struct vm_masm *m, uint32_t size, unsigned dst, uint64_t value);
static void a64_add_imm(struct vm_masm *m, uint32_t size, int subtract, int flags, unsigned dst, unsigned src, int32_t value);
static int a64_bitmask(uint64_t value, uint32_t *fields);
static void a64_logical_imm(struct vm_masm *m, uint32_t immediate, uint32_t registers, enum vm_masm_reg dst, enum vm_masm_reg a, int32_t value);
static void a64_bitfield(struct vm_masm *m, uint32_t opcode, unsigned dst, unsigned src, unsigned rotate, unsigned top);
static void a64_mem(struct vm_masm *m, uint32_t unscaled, unsigned scale, unsigned rt, unsigned rn, int64_t disp);
static void a64_index(struct vm_masm *m, uint32_t unscaled, enum vm_masm_reg reg, enum vm_masm_reg base, enum vm_masm_reg index, unsigned shift, int32_t disp);
static void a64_to_label(struct vm_masm *m, uint32_t opcode, uint32_t kind, vm_masm_label label);
static void a64_jcc(struct vm_masm *m, enum vm_masm_cond cond, vm_masm_label label);
static void a64_farith(struct vm_masm *m, uint32_t opcode, enum vm_masm_freg dst, enum vm_masm_freg a, enum vm_masm_freg b);
static void a64_fbranch(struct vm_masm *m, uint32_t opcode, enum vm_masm_fcond cond, enum vm_masm_freg a, enum vm_masm_freg b, vm_masm_label label);
static void a64_funary(struct vm_masm *m, uint32_t opcode, enum vm_masm_freg dst, enum vm_masm_freg a);
static void a64_arguments_move(struct vm_masm *m, uint32_t count, const struct vm_masm_arg *args);
static int a64_reaches(uint64_t from, uint64_t to);
static int a64_call_reaches(const struct vm_masm *m, uint64_t address);

/*
 * Gives the most machine code of one unit.
 */
size_t
vm_masm_code_max(void)
{
	return A64_CODE_MAX;
}

/*
 * Gives the distance a conditional branch to a cold path surely reaches: the
 * unit's code is no larger than a B.cond reaches, so the cold paths need no
 * island.
 */
uint32_t
vm_masm_island_reach(void)
{
	return UINT32_MAX;
}

/*
 * Resolves one waiting place: the offset in instructions from the branch to
 * the label, in the field its kind names.
 */
int
vm_masm_arch_patch(
	struct vm_masm *m,
	const struct vm_masm_fixup *fixup,
	uint32_t target)
{
	const unsigned char *at;
	int64_t words;
	uint32_t word;

	/* The distance in bytes from the branch itself, which counts in whole instructions. */
	words = (int64_t)target - (int64_t)fixup->at;
	if (words % 4 != 0)
		return EINVAL;
	words /= 4;

	/* A place outside the code is a misuse. */
	if ((size_t)fixup->at + 4U > m->size)
		return EINVAL;

	/* The instruction as it was written, with the field zero. */
	at = &m->bytes[fixup->at];
	word = (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);

	/*
	 * B.cond holds 19 bits of the offset at bit 5, B holds 26 at bit 0.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; B.cond, imm19 at bits 5-23; B, imm26 at bits
	 * 0-25).
	 */
	if (fixup->kind == A64_FIXUP_IMM19) {
		if (words < -(int64_t)(1 << 18) || words >= (int64_t)(1 << 18))
			return E2BIG;
		word |= ((uint32_t)words & 0x7ffffU) << 5;
	} else if (fixup->kind == A64_FIXUP_IMM26) {
		if (words < -(int64_t)(1 << 25) || words >= (int64_t)(1 << 25))
			return E2BIG;
		word |= (uint32_t)words & 0x3ffffffU;
	} else {
		return EINVAL;
	}

	/* Writes it over the instruction. */
	vm_masm_patch32(m, fixup->at, word);
	return m->error;
}

/*
 * Writes a unit's entry, called from C as entry(run, registers, consts,
 * target): it builds the native frame, sets the fixed registers and branches
 * to target.
 */
void
vm_masm_prologue(
	struct vm_masm *m)
{
	/*
	 * stp x29, x30, [sp, #-16]!; mov x29, sp: the frame a debugger walks.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; STP, 64-bit pre-index, the base 0xa9800000 with
	 * imm7 (scaled by 8) at bit 15, Rt2 at bit 10, Rn at bit 5; ADD
	 * (immediate) with Rn sp, which is MOV from sp).
	 */
	a64_emit(m, 0xa9bf7bfdU);
	a64_add_imm(m, A64_X, 0, 0, A64_X29, A64_SP, 0);

	/*
	 * stp x19, x20, [sp, #-16]!; stp x21, x22, [sp, #-16]!: the callee-saved
	 * registers the fixed ones live in.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; STP, 64-bit pre-index, as above).
	 */
	a64_emit(m, 0xa9bf53f3U);
	a64_emit(m, 0xa9bf5bf5U);

	/* sub sp, sp, #16: the scratch slots, with the stack still aligned to 16. */
	a64_add_imm(m, A64_X, 1, 0, A64_SP, A64_SP, (int32_t)A64_SCRATCH_BYTES);

	/* The fixed registers: run, registers, the constant table (x0 to x2) and the tag. */
	a64_mov_reg(m, A64_X, A64_X19, A64_X0);
	a64_mov_reg(m, A64_X, A64_X20, 1U);
	a64_mov_reg(m, A64_X, A64_X21, 2U);
	a64_mov_imm(m, A64_X, A64_X22, VM_MASM_TAG_VALUE);

	/*
	 * br x3: to the instruction the entry was asked for.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; BR, 0xd61f0000 with Rn at bit 5).
	 */
	a64_emit(m, 0xd61f0000U | (A64_X3 << 5));
}

/*
 * Binds exit and writes a unit's exit there: the status is in RET, and the
 * native frame the entry built is taken down.
 */
void
vm_masm_epilogue(
	struct vm_masm *m,
	vm_masm_label exit)
{
	/* The exit's label. */
	vm_masm_bind(m, exit);

	/* add sp, sp, #16: the scratch slots. */
	a64_add_imm(m, A64_X, 0, 0, A64_SP, A64_SP, (int32_t)A64_SCRATCH_BYTES);

	/*
	 * ldp x21, x22, [sp], #16; ldp x19, x20, [sp], #16; ldp x29, x30, [sp],
	 * #16: the reverse order of the entry's saves; ret to x30.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; LDP, 64-bit post-index, the base 0xa8c00000;
	 * RET, 0xd65f03c0 with Rn x30).
	 */
	a64_emit(m, 0xa8c15bf5U);
	a64_emit(m, 0xa8c153f3U);
	a64_emit(m, 0xa8c17bfdU);
	a64_emit(m, 0xd65f03c0U);
}

/*
 * Copies a register's 64 bits to another (nothing when they are the same).
 */
void
vm_masm_mov(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, src);

	/* The same register needs no instruction. */
	if (d == s)
		return;

	/* mov dst, src. */
	a64_mov_reg(m, A64_X, d, s);
}

/*
 * Sets a register to a constant of 64 bits.
 */
void
vm_masm_mov_imm(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	int64_t value)
{
	unsigned d;

	/* The physical register. */
	d = a64_reg(m, dst);

	/* At most four instructions. */
	a64_mov_imm(m, A64_X, d, (uint64_t)value);
}

/*
 * Sets a register to a constant of 32 bits, sign-extended to 64.
 */
void
vm_masm_mov_imm32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	int32_t value)
{
	unsigned d;

	/* The physical register. */
	d = a64_reg(m, dst);

	/* The sign-extended value. */
	a64_mov_imm(m, A64_X, d, (uint64_t)(int64_t)value);
}

/*
 * Loads 64 bits from base plus disp.
 */
void
vm_masm_load64(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = a64_reg(m, dst);
	b = a64_reg(m, base);

	/* ldr dst, [base, disp]. */
	a64_mem(m, A64_LDUR_X, 3U, d, b, disp);
}

/*
 * Loads 32 bits from base plus disp, zero-extended.
 */
void
vm_masm_load32u(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = a64_reg(m, dst);
	b = a64_reg(m, base);

	/* ldr dst32, [base, disp], which clears the high half. */
	a64_mem(m, A64_LDUR_W, 2U, d, b, disp);
}

/*
 * Loads 32 bits from base plus disp, sign-extended.
 */
void
vm_masm_load32s(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = a64_reg(m, dst);
	b = a64_reg(m, base);

	/* ldrsw dst, [base, disp]. */
	a64_mem(m, A64_LDURSW, 2U, d, b, disp);
}

/*
 * Loads 8 bits from base plus disp, zero-extended.
 */
void
vm_masm_load8u(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = a64_reg(m, dst);
	b = a64_reg(m, base);

	/* ldrb dst32, [base, disp]. */
	a64_mem(m, A64_LDURB, 0U, d, b, disp);
}

/*
 * Stores 64 bits at base plus disp.
 */
void
vm_masm_store64(
	struct vm_masm *m,
	enum vm_masm_reg src,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned s;
	unsigned b;

	/* The physical registers. */
	s = a64_reg(m, src);
	b = a64_reg(m, base);

	/* str src, [base, disp]. */
	a64_mem(m, A64_STUR_X, 3U, s, b, disp);
}

/*
 * Stores the low 32 bits of src at base plus disp.
 */
void
vm_masm_store32(
	struct vm_masm *m,
	enum vm_masm_reg src,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned s;
	unsigned b;

	/* The physical registers. */
	s = a64_reg(m, src);
	b = a64_reg(m, base);

	/* str src32, [base, disp]. */
	a64_mem(m, A64_STUR_W, 2U, s, b, disp);
}

/*
 * Stores the low 8 bits of src at base plus disp.
 */
void
vm_masm_store8(
	struct vm_masm *m,
	enum vm_masm_reg src,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned s;
	unsigned b;

	/* The physical registers. */
	s = a64_reg(m, src);
	b = a64_reg(m, base);

	/* strb src32, [base, disp]. */
	a64_mem(m, A64_STURB, 0U, s, b, disp);
}

/*
 * Stores a constant of 32 bits at base plus disp.
 */
void
vm_masm_store32_imm(
	struct vm_masm *m,
	enum vm_masm_reg base,
	int32_t disp,
	int32_t value)
{
	unsigned b;
	unsigned s;

	/* The physical register. */
	b = a64_reg(m, base);

	/* The zero register holds 0; any other constant goes through x16. */
	s = A64_ZR;
	if (value != 0) {
		a64_mov_imm(m, A64_W, A64_X16, (uint64_t)(uint32_t)value);
		s = A64_X16;
	}

	/* str s32, [base, disp]. */
	a64_mem(m, A64_STUR_W, 2U, s, b, disp);
}

/*
 * Stores a constant of 8 bits at base plus disp.
 */
void
vm_masm_store8_imm(
	struct vm_masm *m,
	enum vm_masm_reg base,
	int32_t disp,
	uint8_t value)
{
	unsigned b;
	unsigned s;

	/* The physical register. */
	b = a64_reg(m, base);

	/* The zero register holds 0; any other constant goes through x16. */
	s = A64_ZR;
	if (value != 0U) {
		a64_mov_imm(m, A64_W, A64_X16, value);
		s = A64_X16;
	}

	/* strb s32, [base, disp]. */
	a64_mem(m, A64_STURB, 0U, s, b, disp);
}

/*
 * Loads 64 bits from base plus index shifted left by shift (0 to 3) plus
 * disp.
 */
void
vm_masm_load64_index(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg base,
	enum vm_masm_reg index,
	unsigned shift,
	int32_t disp)
{
	/* ldr dst, [base + index * scale + disp]. */
	a64_index(m, A64_LDUR_X, dst, base, index, shift, disp);
}

/*
 * Stores 64 bits at base plus index shifted left by shift (0 to 3) plus
 * disp.
 */
void
vm_masm_store64_index(
	struct vm_masm *m,
	enum vm_masm_reg src,
	enum vm_masm_reg base,
	enum vm_masm_reg index,
	unsigned shift,
	int32_t disp)
{
	/* str src, [base + index * scale + disp]. */
	a64_index(m, A64_STUR_X, src, base, index, shift, disp);
}

/*
 * Loads a scratch slot of the native frame.
 */
void
vm_masm_load_scratch(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	uint32_t slot)
{
	unsigned d;

	/* The physical register. */
	d = a64_reg(m, dst);

	/* A slot the frame does not have. */
	if (slot >= VM_MASM_SCRATCH_SLOTS) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* ldr dst, [sp, 8 * slot]. */
	a64_mem(m, A64_LDUR_X, 3U, d, A64_SP, (int64_t)VM_MASM_SCRATCH_AT(slot));
}

/*
 * Stores a register in a scratch slot of the native frame.
 */
void
vm_masm_store_scratch(
	struct vm_masm *m,
	enum vm_masm_reg src,
	uint32_t slot)
{
	unsigned s;

	/* The physical register. */
	s = a64_reg(m, src);

	/* A slot the frame does not have. */
	if (slot >= VM_MASM_SCRATCH_SLOTS) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* str src, [sp, 8 * slot]. */
	a64_mem(m, A64_STUR_X, 3U, s, A64_SP, (int64_t)VM_MASM_SCRATCH_AT(slot));
}

/*
 * Takes the locals: moves sp down by their bytes, which fit the immediate.
 */
void
vm_masm_frame_take(
	struct vm_masm *m,
	uint32_t slots)
{
	uint32_t bytes;

	/* The bytes, a multiple of 16; none for no slot or a take that may not be made. */
	bytes = vm_masm_locals_take(m, slots);
	if (bytes == 0U)
		return;

	/* sub sp, sp, #bytes. */
	a64_add_imm(m, A64_X, 1, 0, A64_SP, A64_SP, (int32_t)bytes);
}

/*
 * Gives the locals back: moves sp up by their bytes.
 */
void
vm_masm_frame_drop(
	struct vm_masm *m,
	uint32_t slots)
{
	uint32_t bytes;

	/* The bytes the take moved sp by. */
	bytes = vm_masm_locals_drop(m, slots);
	if (bytes == 0U)
		return;

	/* add sp, sp, #bytes. */
	a64_add_imm(m, A64_X, 0, 0, A64_SP, A64_SP, (int32_t)bytes);
}

/*
 * Loads a local's slot.
 */
void
vm_masm_load_local(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	uint32_t slot)
{
	unsigned d;
	int taken;

	/* The physical register. */
	d = a64_reg(m, dst);

	/* A slot the unit has not taken. */
	taken = vm_masm_local_taken(m, (int64_t)slot);
	if (!taken)
		return;

	/* ldr d, [sp, #local]. */
	a64_mem(m, A64_LDUR_X, 3U, d, A64_SP, (int64_t)VM_MASM_LOCAL_AT(slot));
}

/*
 * Stores a register in a local's slot.
 */
void
vm_masm_store_local(
	struct vm_masm *m,
	enum vm_masm_reg src,
	uint32_t slot)
{
	unsigned s;
	int taken;

	/* The physical register. */
	s = a64_reg(m, src);

	/* A slot the unit has not taken. */
	taken = vm_masm_local_taken(m, (int64_t)slot);
	if (!taken)
		return;

	/* str s, [sp, #local]. */
	a64_mem(m, A64_STUR_X, 3U, s, A64_SP, (int64_t)VM_MASM_LOCAL_AT(slot));
}

/*
 * Adds two registers' 64 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; ADD (shifted register), 64-bit, 0x8b000000 with Rm
 * at bit 16, imm6 at bit 10, Rn at bit 5).
 */
void
vm_masm_add(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0x8b000000U, dst, a, b);
}

/*
 * Subtracts b from a in 64 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; SUB (shifted register), 64-bit, 0xcb000000).
 */
void
vm_masm_sub(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0xcb000000U, dst, a, b);
}

/*
 * Ands two registers' 64 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; AND (shifted register), 64-bit, 0x8a000000).
 */
void
vm_masm_and(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0x8a000000U, dst, a, b);
}

/*
 * Ors two registers' 64 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; ORR (shifted register), 64-bit, 0xaa000000).
 */
void
vm_masm_or(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0xaa000000U, dst, a, b);
}

/*
 * Exclusive-ors two registers' 64 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; EOR (shifted register), 64-bit, 0xca000000).
 */
void
vm_masm_xor(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0xca000000U, dst, a, b);
}

/*
 * Adds a sign-extended constant to a register's 64 bits.
 */
void
vm_masm_addi(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, a);

	/* add dst, a, value, or a subtraction of its negation. */
	a64_add_imm(m, A64_X, 0, 0, d, s, value);
}

/*
 * Ands a register's 64 bits with a sign-extended constant.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; AND (immediate), 64-bit, 0x92000000; AND (shifted
 * register), 0x8a000000).
 */
void
vm_masm_andi(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	a64_logical_imm(m, 0x92000000U, 0x8a000000U, dst, a, value);
}

/*
 * Ors a register's 64 bits with a sign-extended constant.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; ORR (immediate), 64-bit, 0xb2000000; ORR (shifted
 * register), 0xaa000000).
 */
void
vm_masm_ori(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	a64_logical_imm(m, 0xb2000000U, 0xaa000000U, dst, a, value);
}

/*
 * Exclusive-ors a register's 64 bits with a sign-extended constant.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; EOR (immediate), 64-bit, 0xd2000000; EOR (shifted
 * register), 0xca000000).
 */
void
vm_masm_xori(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	a64_logical_imm(m, 0xd2000000U, 0xca000000U, dst, a, value);
}

/*
 * Shifts a register's 64 bits left by a constant (0 to 63).
 */
void
vm_masm_shli(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	unsigned count)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, a);

	/* A count past the register's bits. */
	if (count > 63U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/*
	 * lsl dst, a, count, which is UBFM with immr = -count mod 64 and imms =
	 * 63 - count.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; UBFM, 64-bit, 0xd3400000 with immr at bit 16
	 * and imms at bit 10; the LSL (immediate) alias).
	 */
	a64_bitfield(m, 0xd3400000U, d, s, (64U - count) & 63U, 63U - count);
}

/*
 * Shifts a register's 64 bits right by a constant (0 to 63), with zeros.
 */
void
vm_masm_shri(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	unsigned count)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, a);

	/* A count past the register's bits. */
	if (count > 63U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/*
	 * lsr dst, a, count.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; UBFM, 64-bit; the LSR (immediate) alias: immr =
	 * count, imms = 63).
	 */
	a64_bitfield(m, 0xd3400000U, d, s, count, 63U);
}

/*
 * Shifts a register's 64 bits right by a constant (0 to 63), with the sign.
 */
void
vm_masm_sari(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	unsigned count)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, a);

	/* A count past the register's bits. */
	if (count > 63U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/*
	 * asr dst, a, count.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; SBFM, 64-bit, 0x93400000; the ASR (immediate)
	 * alias: immr = count, imms = 63).
	 */
	a64_bitfield(m, 0x93400000U, d, s, count, 63U);
}

/*
 * Multiplies a by b.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; MADD, 64-bit, 0x9b000000 with Rm at bit 16, Ra at
 * bit 10, Rn at bit 5: Ra + Rn * Rm; MUL is MADD with XZR as Ra, 0x9b007c00).
 */
void
vm_masm_mul(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0x9b007c00U, dst, a, b);
}

/*
 * Shifts a left by count's low 6 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; LSLV, 64-bit, 0x9ac02000 with Rm at bit 16; a
 * variable shift of X registers counts by Rm mod 64).
 */
void
vm_masm_shl(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	a64_three(m, 0x9ac02000U, dst, a, count);
}

/*
 * Shifts a right by count's low 6 bits, with zeros.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; LSRV, 64-bit, 0x9ac02400).
 */
void
vm_masm_shr(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	a64_three(m, 0x9ac02400U, dst, a, count);
}

/*
 * Shifts a right by count's low 6 bits, with the sign.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; ASRV, 64-bit, 0x9ac02800).
 */
void
vm_masm_sar(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	a64_three(m, 0x9ac02800U, dst, a, count);
}

/*
 * Rotates a right by count's low 6 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; RORV, 64-bit, 0x9ac02c00).
 */
void
vm_masm_rotr(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	a64_three(m, 0x9ac02c00U, dst, a, count);
}

/*
 * Adds two registers' low 32 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; ADD (shifted register), 32-bit, 0x0b000000; a W
 * result clears the high half).
 */
void
vm_masm_add32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0x0b000000U, dst, a, b);
}

/*
 * Subtracts b's low 32 bits from a's.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; SUB (shifted register), 32-bit, 0x4b000000).
 */
void
vm_masm_sub32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0x4b000000U, dst, a, b);
}

/*
 * Ands two registers' low 32 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; AND (shifted register), 32-bit, 0x0a000000).
 */
void
vm_masm_and32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0x0a000000U, dst, a, b);
}

/*
 * Ors two registers' low 32 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; ORR (shifted register), 32-bit, 0x2a000000).
 */
void
vm_masm_or32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0x2a000000U, dst, a, b);
}

/*
 * Exclusive-ors two registers' low 32 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; EOR (shifted register), 32-bit, 0x4a000000).
 */
void
vm_masm_xor32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0x4a000000U, dst, a, b);
}

/*
 * Shifts a's low 32 bits left by count's low 5 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; LSLV, 32-bit, 0x1ac02000 with Rm at bit 16; a
 * variable shift of W registers counts by Rm mod 32).
 */
void
vm_masm_shl32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	a64_three(m, 0x1ac02000U, dst, a, count);
}

/*
 * Shifts a's low 32 bits right by count's low 5 bits, with zeros.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; LSRV, 32-bit, 0x1ac02400).
 */
void
vm_masm_shr32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	a64_three(m, 0x1ac02400U, dst, a, count);
}

/*
 * Shifts a's low 32 bits right by count's low 5 bits, with the sign.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; ASRV, 32-bit, 0x1ac02800).
 */
void
vm_masm_sar32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	a64_three(m, 0x1ac02800U, dst, a, count);
}

/*
 * Multiplies a's low 32 bits by b's.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; MADD, 32-bit, 0x1b000000; MUL is MADD with WZR as
 * Ra, 0x1b007c00).
 */
void
vm_masm_mul32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	a64_three(m, 0x1b007c00U, dst, a, b);
}

/*
 * Rotates a's low 32 bits right by count's low 5 bits.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; RORV, 32-bit, 0x1ac02c00).
 */
void
vm_masm_rotr32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	a64_three(m, 0x1ac02c00U, dst, a, count);
}

/*
 * Inverts a's low 32 bits.
 */
void
vm_masm_not32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, a);

	/*
	 * mvn dst32, a32 (ORN with wzr), which clears the high half.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; ORN (shifted register), 32-bit, 0x2a200000).
	 */
	a64_emit(m, 0x2a200000U | (s << 16) | (A64_ZR << 5) | d);
}

/*
 * Copies a's low 32 bits with the high half cleared.
 */
void
vm_masm_zext32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, a);

	/* mov dst32, a32, also when they are the same register. */
	a64_mov_reg(m, A64_W, d, s);
}

/*
 * Copies a's low 32 bits sign-extended to 64.
 */
void
vm_masm_sext32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, a);

	/*
	 * sxtw dst, a32, which is SBFM with immr = 0 and imms = 31.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; SBFM, 64-bit; the SXTW alias).
	 */
	a64_bitfield(m, 0x93400000U, d, s, 0U, 31U);
}

/*
 * Adds two registers' low 32 bits and branches to label on a signed
 * overflow.
 */
void
vm_masm_add32_ovf(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b,
	vm_masm_label label)
{
	/*
	 * adds dst32, a32, b32; b.vs label.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; ADDS (shifted register), 32-bit, 0x2b000000).
	 */
	a64_three(m, 0x2b000000U, dst, a, b);
	a64_to_label(m, 0x54000000U | A64_VS, A64_FIXUP_IMM19, label);
}

/*
 * Subtracts b's low 32 bits from a's and branches to label on a signed
 * overflow.
 */
void
vm_masm_sub32_ovf(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b,
	vm_masm_label label)
{
	/*
	 * subs dst32, a32, b32; b.vs label.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; SUBS (shifted register), 32-bit, 0x6b000000).
	 */
	a64_three(m, 0x6b000000U, dst, a, b);
	a64_to_label(m, 0x54000000U | A64_VS, A64_FIXUP_IMM19, label);
}

/*
 * Adds a constant to a register's low 32 bits and branches to label on a
 * signed overflow.
 */
void
vm_masm_add32i_ovf(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value,
	vm_masm_label label)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, a);

	/* adds dst32, a32, value (or subs of its negation, which overflows the same); b.vs label. */
	a64_add_imm(m, A64_W, 0, 1, d, s, value);
	a64_to_label(m, 0x54000000U | A64_VS, A64_FIXUP_IMM19, label);
}

/*
 * Gives the remainder of T0 by T1 in T0, losing T2.
 */
void
vm_masm_srem32(
	struct vm_masm *m)
{
	/*
	 * sdiv w11, w9, w10; msub w9, w11, w10, w9: T0 is w9, T1 w10 and T2 w11.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; SDIV, 32-bit, 0x1ac00c00; MSUB, 32-bit,
	 * 0x1b008000 with Rm at bit 16, Ra at bit 10, Rn at bit 5: Ra - Rn * Rm).
	 */
	a64_emit(m, 0x1ac00c00U | (A64_X10 << 16) | (A64_X9 << 5) | A64_X11);
	a64_emit(m, 0x1b008000U | (A64_X10 << 16) | (A64_X9 << 10) | (A64_X11 << 5) | A64_X9);
}

/*
 * Divides T0 by T1 (T0 is x9, T1 x10 and T2 x11) and gives the quotient or the
 * remainder in T0.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; SDIV 0x1ac00c00 and UDIV 0x1ac00800 for 32 bits,
 * 0x9ac00c00 and 0x9ac00800 for 64; MSUB 0x1b008000 and 0x9b008000 with Rm at
 * bit 16, Ra at bit 10, Rn at bit 5: Ra - Rn * Rm).
 */
void
vm_masm_divide(
	struct vm_masm *m,
	enum vm_masm_division kind,
	int wide)
{
	uint32_t division;
	uint32_t subtraction;

	/* A kind that is not one. */
	if ((unsigned)kind >= (unsigned)VM_MASM_DIVISION_COUNT) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The 32-bit opcodes, signed or unsigned, then their sizes. */
	division = 0x1ac00800U;
	if (kind == VM_MASM_DIVS || kind == VM_MASM_REMS)
		division = 0x1ac00c00U;
	subtraction = 0x1b008000U;
	if (wide != 0) {
		division |= A64_X;
		subtraction |= A64_X;
	}

	/* A quotient: div x9, x9, x10. */
	if (kind == VM_MASM_DIVS || kind == VM_MASM_DIVU) {
		a64_emit(m, division | (A64_X10 << 16) | (A64_X9 << 5) | A64_X9);
		return;
	}

	/* A remainder: div x11, x9, x10; msub x9, x11, x10, x9. */
	a64_emit(m, division | (A64_X10 << 16) | (A64_X9 << 5) | A64_X11);
	a64_emit(m, subtraction | (A64_X10 << 16) | (A64_X9 << 10) | (A64_X11 << 5) | A64_X9);
}

/*
 * Compares a with b in 64 bits and branches to label when cond holds.
 */
void
vm_masm_branch(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	enum vm_masm_reg a,
	enum vm_masm_reg b,
	vm_masm_label label)
{
	unsigned s;
	unsigned t;

	/* The physical registers. */
	s = a64_reg(m, a);
	t = a64_reg(m, b);

	/*
	 * cmp a, b (SUBS into xzr); b.cond label.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; SUBS (shifted register), 64-bit, 0xeb000000).
	 */
	a64_emit(m, 0xeb000000U | (t << 16) | (s << 5) | A64_ZR);
	a64_jcc(m, cond, label);
}

/*
 * Compares a's low 32 bits with b's and branches to label when cond holds.
 */
void
vm_masm_branch32(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	enum vm_masm_reg a,
	enum vm_masm_reg b,
	vm_masm_label label)
{
	unsigned s;
	unsigned t;

	/* The physical registers. */
	s = a64_reg(m, a);
	t = a64_reg(m, b);

	/*
	 * cmp a32, b32; b.cond label.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; SUBS (shifted register), 32-bit, 0x6b000000).
	 */
	a64_emit(m, 0x6b000000U | (t << 16) | (s << 5) | A64_ZR);
	a64_jcc(m, cond, label);
}

/*
 * Compares a with a sign-extended constant in 64 bits and branches to label
 * when cond holds.
 */
void
vm_masm_branch_imm(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	enum vm_masm_reg a,
	int32_t value,
	vm_masm_label label)
{
	unsigned s;

	/* The physical register. */
	s = a64_reg(m, a);

	/* cmp a, value (SUBS into xzr, or ADDS of the negation: the same flags); b.cond label. */
	a64_add_imm(m, A64_X, 1, 1, A64_ZR, s, value);
	a64_jcc(m, cond, label);
}

/*
 * Compares a's low 32 bits with a constant and branches to label when cond
 * holds.
 */
void
vm_masm_branch32_imm(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	enum vm_masm_reg a,
	int32_t value,
	vm_masm_label label)
{
	unsigned s;

	/* The physical register. */
	s = a64_reg(m, a);

	/* cmp a32, value; b.cond label. */
	a64_add_imm(m, A64_W, 1, 1, A64_ZR, s, value);
	a64_jcc(m, cond, label);
}

/*
 * Jumps to label.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; B, 0x14000000 with imm26).
 */
void
vm_masm_jump(
	struct vm_masm *m,
	vm_masm_label label)
{
	a64_to_label(m, 0x14000000U, A64_FIXUP_IMM26, label);
}

/*
 * Copies a register's 64 bits to a double register.
 */
void
vm_masm_fmov_from(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_freg(m, dst);
	s = a64_reg(m, src);

	/*
	 * fmov dst, src.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; FMOV (general), 64-bit register to
	 * double-precision, 0x9e670000).
	 */
	a64_emit(m, 0x9e670000U | (s << 5) | d);
}

/*
 * Copies a double register's 64 bits to a register.
 */
void
vm_masm_fmov_to(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_freg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_freg(m, src);

	/*
	 * fmov dst, src.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; FMOV (general), double-precision to 64-bit
	 * register, 0x9e660000).
	 */
	a64_emit(m, 0x9e660000U | (s << 5) | d);
}

/*
 * Adds two doubles.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; FADD (scalar), double-precision, 0x1e602800 with Rm
 * at bit 16, Rn at bit 5).
 */
void
vm_masm_fadd(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	a64_farith(m, 0x1e602800U, dst, a, b);
}

/*
 * Subtracts the double b from a.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; FSUB (scalar), double-precision, 0x1e603800).
 */
void
vm_masm_fsub(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	a64_farith(m, 0x1e603800U, dst, a, b);
}

/*
 * Multiplies two doubles.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; FMUL (scalar), double-precision, 0x1e600800).
 */
void
vm_masm_fmul(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	a64_farith(m, 0x1e600800U, dst, a, b);
}

/*
 * Divides the double a by b.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; FDIV (scalar), double-precision, 0x1e601800).
 */
void
vm_masm_fdiv(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	a64_farith(m, 0x1e601800U, dst, a, b);
}

/*
 * Turns a double's sign bit over.
 */
void
vm_masm_fneg(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_freg(m, dst);
	s = a64_freg(m, a);

	/*
	 * fneg dst, a, which changes the sign bit only, a NaN's too.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; FNEG (scalar), double-precision, 0x1e614000).
	 */
	a64_emit(m, 0x1e614000U | (s << 5) | d);
}

/*
 * Makes the double of the int32 in a register's low 32 bits.
 */
void
vm_masm_fcvt_from_i32(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_freg(m, dst);
	s = a64_reg(m, src);

	/*
	 * scvtf dst, src32.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; SCVTF (scalar, integer), 32-bit to
	 * double-precision, 0x1e620000).
	 */
	a64_emit(m, 0x1e620000U | (s << 5) | d);
}

/*
 * Makes the int32 of a double's whole part in a register's low 32 bits; a
 * NaN gives 0 and one out of range the nearest end (no trap, while FPCR traps
 * nothing).
 */
void
vm_masm_fcvt_to_i32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_freg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_freg(m, src);

	/*
	 * fcvtzs dst32, src.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; FCVTZS (scalar, integer), double-precision to
	 * 32-bit, 0x1e780000; FPToFixed saturates and gives 0 for a NaN).
	 */
	a64_emit(m, 0x1e780000U | (s << 5) | d);
}

/*
 * Makes the double of a single.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; FCVT, single-precision to double-precision,
 * 0x1e22c000).
 */
void
vm_masm_fpromote(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	/* fcvt dst64, a32. */
	a64_funary(m, 0x1e22c000U, dst, a);
}

/*
 * Makes the single of a double (rounding as FPCR says, to nearest).
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; FCVT, double-precision to single-precision,
 * 0x1e624000).
 */
void
vm_masm_fdemote(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	/* fcvt dst32, a64. */
	a64_funary(m, 0x1e624000U, dst, a);
}

/*
 * Makes the double of a register's int64.
 */
void
vm_masm_fcvt_from_i64(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_freg(m, dst);
	s = a64_reg(m, src);

	/*
	 * scvtf dst, src64.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; SCVTF (scalar, integer), 64-bit to
	 * double-precision, 0x9e620000).
	 */
	a64_emit(m, 0x9e620000U | (s << 5) | d);
}

/*
 * Makes the single of a register's int64.
 */
void
vm_masm_fcvt32_from_i64(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_freg(m, dst);
	s = a64_reg(m, src);

	/*
	 * scvtf dst32, src64.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; SCVTF (scalar, integer), 64-bit to
	 * single-precision, 0x9e220000).
	 */
	a64_emit(m, 0x9e220000U | (s << 5) | d);
}

/*
 * Makes the int64 of a double's whole part; a NaN gives 0 and one out of range
 * the nearest end (no trap, while FPCR traps nothing).
 */
void
vm_masm_fcvt_to_i64(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_freg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_freg(m, src);

	/*
	 * fcvtzs dst64, src.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; FCVTZS (scalar, integer), double-precision to
	 * 64-bit, 0x9e780000; FPToFixed saturates and gives 0 for a NaN).
	 */
	a64_emit(m, 0x9e780000U | (s << 5) | d);
}

/*
 * Loads a double from the constant table.
 */
void
vm_masm_fload_const(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	uint32_t index)
{
	unsigned d;

	/* An entry past what a displacement reaches. */
	if (index > (uint32_t)(INT32_MAX / 8)) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* ldr dst, [CONSTS, 8 * index]. */
	d = a64_freg(m, dst);
	a64_mem(m, A64_LDUR_D, 3U, d, A64_X21, (int64_t)index * 8);
}

/*
 * Compares two doubles and branches to label when cond holds.
 */
void
vm_masm_fbranch(
	struct vm_masm *m,
	enum vm_masm_fcond cond,
	enum vm_masm_freg a,
	enum vm_masm_freg b,
	vm_masm_label label)
{
	/*
	 * fcmp a, b, of doubles.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; FCMP, double-precision, 0x1e602000).
	 */
	a64_fbranch(m, 0x1e602000U, cond, a, b, label);
}

/*
 * Loads a double from memory.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; LDUR (SIMD&FP), 64-bit, 0xfc400000).
 */
void
vm_masm_fload64(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = a64_freg(m, dst);
	b = a64_reg(m, base);

	/* ldr dst, [base, disp]. */
	a64_mem(m, A64_LDUR_D, 3U, d, b, disp);
}

/*
 * Stores a double to memory.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; STUR (SIMD&FP), 64-bit, 0xfc000000).
 */
void
vm_masm_fstore64(
	struct vm_masm *m,
	enum vm_masm_freg src,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned s;
	unsigned b;

	/* The physical registers. */
	s = a64_freg(m, src);
	b = a64_reg(m, base);

	/* str src, [base, disp]. */
	a64_mem(m, A64_STUR_D, 3U, s, b, disp);
}

/*
 * Takes the square root of a double.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; FSQRT (scalar), double-precision, 0x1e61c000).
 */
void
vm_masm_fsqrt(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	a64_funary(m, 0x1e61c000U, dst, a);
}

/*
 * Loads a single from memory.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; LDUR (SIMD&FP), 32-bit, 0xbc400000).
 */
void
vm_masm_fload32(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = a64_freg(m, dst);
	b = a64_reg(m, base);

	/* ldr dst32, [base, disp], which clears the rest of the register. */
	a64_mem(m, A64_LDUR_S, 2U, d, b, disp);
}

/*
 * Copies a single's 32 bits to a register, whose high half becomes 0.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; FMOV (general), single-precision to 32-bit
 * register, 0x1e260000; a write of a W register clears the high half).
 */
void
vm_masm_fmov32_to(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_freg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_freg(m, src);

	/* fmov dst32, src32. */
	a64_emit(m, 0x1e260000U | (s << 5) | d);
}

/*
 * Does the arithmetic of op on two singles.
 */
void
vm_masm_farith32(
	struct vm_masm *m,
	enum vm_masm_arithmetic op,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	/* Not an operation. */
	if ((unsigned)op >= (unsigned)VM_MASM_ARITHMETIC_COUNT) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* f<op> dst, a, b of singles. */
	a64_farith(m, a64_single_opcodes[op], dst, a, b);
}

/*
 * Takes the square root of a single.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; FSQRT (scalar), single-precision, 0x1e21c000).
 */
void
vm_masm_fsqrt32(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	a64_funary(m, 0x1e21c000U, dst, a);
}

/*
 * Compares two singles and branches to label when cond holds.
 */
void
vm_masm_fbranch32(
	struct vm_masm *m,
	enum vm_masm_fcond cond,
	enum vm_masm_freg a,
	enum vm_masm_freg b,
	vm_masm_label label)
{
	/*
	 * fcmp a, b, of singles.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; FCMP, single-precision, 0x1e202000).
	 */
	a64_fbranch(m, 0x1e202000U, cond, a, b, label);
}

/*
 * Calls the C function at address, number callee, with the arguments in the
 * ABI's argument registers: straight with bl where that reaches, else through
 * x16.
 */
void
vm_masm_call(
	struct vm_masm *m,
	uint32_t callee,
	uint64_t address,
	uint32_t count,
	const struct vm_masm_arg *args)
{
	uint32_t i;
	uint32_t at;
	int reaches;
	int taken;

	/* More arguments than the call takes, or no function. */
	if (count > VM_MASM_ARGS_MAX || address == 0U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* Arguments that are not there. */
	if (count > 0U && args == NULL) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* Moves the registers' values first, as one parallel move. */
	a64_arguments_move(m, count, args);

	/* Then the constants and the slots' addresses, which read no register. */
	for (i = 0; i < count; i++) {
		if (args[i].kind == VM_MASM_ARG_IMM) {
			/* The constant, sign-extended to 64 bits by its caller. */
			a64_mov_imm(m, A64_X, i, (uint64_t)args[i].value);
		} else if (args[i].kind == VM_MASM_ARG_SCRATCH) {
			/* A slot the frame does not have. */
			if (args[i].value < 0 || args[i].value >= (int64_t)VM_MASM_SCRATCH_SLOTS) {
				vm_masm_fail(m, EINVAL);
				return;
			}

			/* add xi, sp, 8 * slot. */
			a64_add_imm(m, A64_X, 0, 0, i, A64_SP, (int32_t)VM_MASM_SCRATCH_AT((uint32_t)args[i].value));
		} else if (args[i].kind == VM_MASM_ARG_LOCAL) {
			/* A slot the unit has not taken. */
			taken = vm_masm_local_taken(m, args[i].value);
			if (!taken)
				return;

			/* add xi, sp, #local, which fits the immediate. */
			a64_add_imm(m, A64_X, 0, 0, i, A64_SP, (int32_t)VM_MASM_LOCAL_AT((uint32_t)args[i].value));
		}
	}

	/*
	 * bl where the function is near enough, the offset left for the linking;
	 * else movz and movk into x16, and blr x16.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; BL, 0x94000000 with imm26 at bits 0-25; BLR,
	 * 0xd63f0000 with Rn at bit 5).
	 */
	reaches = a64_call_reaches(m, address);
	if (reaches) {
		at = (uint32_t)vm_masm_offset(m);
		a64_emit(m, 0x94000000U);
		vm_masm_put_site(m, at, callee, address);
		return;
	}
	a64_mov_imm(m, A64_X, A64_X16, address);
	a64_emit(m, 0xd63f0000U | (A64_X16 << 5));
	m->far_calls++;
}

/*
 * Goes on in another unit's code: REGS from scratch slot 0, CONSTS from slot
 * 1, then a branch to the address in RET.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; LDR (immediate), 64-bit unsigned offset; BR,
 * 0xd61f0000 with Rn at bit 5).
 */
void
vm_masm_enter_unit(
	struct vm_masm *m)
{
	unsigned registers;
	unsigned consts;
	unsigned target;

	/* The other unit's frame and table, then its code. */
	registers = a64_reg(m, VM_MASM_REGS);
	consts = a64_reg(m, VM_MASM_CONSTS);
	target = a64_reg(m, VM_MASM_RET);
	a64_mem(m, A64_LDUR_X, 3U, registers, A64_SP, (int64_t)VM_MASM_SCRATCH_AT(0U));
	a64_mem(m, A64_LDUR_X, 3U, consts, A64_SP, (int64_t)VM_MASM_SCRATCH_AT(1U));
	a64_emit(m, 0xd61f0000U | (target << 5));
}

/* Gives how far a bl reaches. */
uint64_t
vm_masm_call_reach(void)
{
	return UINT64_C(0x8000000);
}

/* A call reaches the whole of the region, or goes through x16: no relay. */
size_t
vm_masm_relay_size(
	uint32_t count,
	int use_far)
{
	(void)count;
	(void)use_far;
	return 0;
}

/* No relay to be near. */
uint32_t
vm_masm_relay_reach(void)
{
	return 0;
}

/* No relay has a far form. */
int
vm_masm_relay_far(
	const uint64_t *addresses,
	uint32_t count,
	uint64_t low,
	uint64_t high)
{
	(void)addresses;
	(void)count;
	(void)low;
	(void)high;
	return 0;
}

/* No relay: nothing is written. */
int
vm_masm_relay(
	unsigned char *bytes,
	uint64_t place,
	const uint64_t *addresses,
	uint32_t count,
	int use_far)
{
	(void)bytes;
	(void)place;
	(void)addresses;
	(void)count;
	(void)use_far;
	return 0;
}

/*
 * Writes the offset of every bl into the code's copy at bytes, which runs at
 * place: EINVAL for one that does not reach.
 */
int
vm_masm_link(
	const struct vm_masm_site *sites,
	uint32_t count,
	unsigned char *bytes,
	uint64_t place,
	uint64_t relay,
	int use_far)
{
	uint64_t from;
	uint32_t word;
	uint32_t at;
	uint32_t i;
	int reaches;

	/* No relay is used. */
	(void)relay;
	(void)use_far;

	/* Each call: the offset counts in instructions from the bl itself. */
	for (i = 0; i < count; i++) {
		at = sites[i].at;
		word = (uint32_t)bytes[at] | ((uint32_t)bytes[at + 1U] << 8) | ((uint32_t)bytes[at + 2U] << 16) |
		    ((uint32_t)bytes[at + 3U] << 24);
		if ((word & 0xfc000000U) != 0x94000000U)
			return EINVAL;
		from = place + at;
		reaches = a64_reaches(from, sites[i].address);
		if (!reaches)
			return EINVAL;
		word = 0x94000000U | ((uint32_t)((sites[i].address - from) >> 2) & 0x3ffffffU);
		bytes[at] = (unsigned char)(word & 0xffU);
		bytes[at + 1U] = (unsigned char)((word >> 8) & 0xffU);
		bytes[at + 2U] = (unsigned char)((word >> 16) & 0xffU);
		bytes[at + 3U] = (unsigned char)((word >> 24) & 0xffU);
	}

	/* Succeeded. */
	return 0;
}

/* Tells whether a bl at from reaches to: a whole number of instructions within 128 MiB. */
static int
a64_reaches(
	uint64_t from,
	uint64_t to)
{
	/* Not a whole number of instructions apart. */
	if (((to - from) & 3U) != 0U)
		return 0;

	/* Forward up to the largest positive offset, backward to the largest negative one. */
	if (to >= from)
		return to - from <= UINT64_C(0x7fffffc);
	return from - to <= UINT64_C(0x8000000);
}

/* Tells whether a bl at any place of the range reaches address. */
static int
a64_call_reaches(
	const struct vm_masm *m,
	uint64_t address)
{
	int low;
	int high;

	/* A range with room for no instruction reaches nothing. */
	if (m->place_high < m->place_low || m->place_high - m->place_low < 4U)
		return 0;

	/* The farthest places of an instruction, which is on a 4-byte boundary. */
	low = a64_reaches((m->place_low + 3U) & ~UINT64_C(3), address);
	high = a64_reaches((m->place_high - 4U) & ~UINT64_C(3), address);
	return low && high;
}

/*
 * Gives a virtual register's physical one, failing the assembler (and giving
 * x9) for a register that is not one.
 */
static unsigned
a64_reg(
	struct vm_masm *m,
	enum vm_masm_reg reg)
{
	/* Not a virtual register. */
	if ((unsigned)reg >= (unsigned)VM_MASM_REG_COUNT) {
		vm_masm_fail(m, EINVAL);
		return A64_X9;
	}

	/* The table's register. */
	return a64_registers[reg];
}

/* Gives the physical double register of a virtual one (F0 to F3 are d0 to d3). */
static unsigned
a64_freg(
	struct vm_masm *m,
	enum vm_masm_freg reg)
{
	/* Not a virtual register. */
	if ((unsigned)reg >= (unsigned)VM_MASM_FREG_COUNT) {
		vm_masm_fail(m, EINVAL);
		return 0;
	}

	/* The same number. */
	return (unsigned)reg;
}

/*
 * Writes one instruction, the low byte first as A64 code is read.
 */
static void
a64_emit(
	struct vm_masm *m,
	uint32_t word)
{
	vm_masm_put32(m, word);
}

/*
 * Writes a three-register operation (rd at bit 0, rn at bit 5, rm at bit 16),
 * which needs no care for overlaps of the operands.
 */
static void
a64_three(
	struct vm_masm *m,
	uint32_t opcode,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	unsigned d;
	unsigned s;
	unsigned t;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, a);
	t = a64_reg(m, b);

	/* op d, s, t. */
	a64_emit(m, opcode | (t << 16) | (s << 5) | d);
}

/*
 * Copies a physical register to another: a 64-bit copy (size A64_X) or a
 * 32-bit one that clears the high half (A64_W).
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; MOV (register), the alias of ORR (shifted register)
 * with the zero register as Rn, 0x2a0003e0 with sf at bit 31).
 */
static void
a64_mov_reg(
	struct vm_masm *m,
	uint32_t size,
	unsigned dst,
	unsigned src)
{
	a64_emit(m, size | 0x2a0003e0U | (src << 16) | dst);
}

/*
 * Sets a physical register to a constant of 64 bits (size A64_X) or of 32
 * (A64_W): one move-wide instruction for the first halfword that differs from
 * the filling (all zeros, or all ones when more halfwords are 0xffff) and a
 * MOVK for each other one that differs, so at most four.
 * Procedure referenced: noct 2.0.3 userland/base/noct/noct/src/core/jit-arm64.c
 * (jit_put_movz, jit_put_movk).
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; MOVN 0x12800000, MOVZ 0x52800000, MOVK 0x72800000,
 * with sf at bit 31, hw at bit 21 and imm16 at bit 5).
 */
static void
a64_mov_imm(
	struct vm_masm *m,
	uint32_t size,
	unsigned dst,
	uint64_t value)
{
	unsigned halves;
	unsigned zeros;
	unsigned ones;
	unsigned i;
	unsigned half;
	unsigned filling;
	int first;

	/* The halfwords the register has, and how many are all zeros or all ones. */
	halves = 2U;
	if (size == A64_X)
		halves = 4U;
	zeros = 0U;
	ones = 0U;
	for (i = 0; i < halves; i++) {
		half = (unsigned)((value >> (16U * i)) & 0xffffU);
		if (half == 0U)
			zeros++;
		if (half == 0xffffU)
			ones++;
	}

	/* MOVN fills with ones, MOVZ with zeros. */
	filling = 0U;
	if (ones > zeros)
		filling = 0xffffU;

	/* The first differing halfword sets the register, the others keep it. */
	first = 1;
	for (i = 0; i < halves; i++) {
		half = (unsigned)((value >> (16U * i)) & 0xffffU);
		if (half == filling)
			continue;
		if (first == 0) {
			a64_emit(m, size | 0x72800000U | (i << 21) | (half << 5) | dst);
		} else if (filling == 0U) {
			a64_emit(m, size | 0x52800000U | (i << 21) | (half << 5) | dst);
		} else {
			/* MOVN takes the halfword inverted. */
			a64_emit(m, size | 0x12800000U | (i << 21) | ((half ^ 0xffffU) << 5) | dst);
		}
		first = 0;
	}

	/* A value that is all filling takes the one instruction with imm16 0. */
	if (first != 0 && filling == 0U) {
		a64_emit(m, size | 0x52800000U | dst);
	} else if (first != 0) {
		a64_emit(m, size | 0x12800000U | dst);
	}
}

/*
 * Writes dst = src + value (subtract 0) or dst = src - value (subtract not
 * 0), of 64 bits or of 32, setting the flags when flags is not 0.  A value of
 * -4095 to 4095 takes the immediate form (of the other operation when
 * negative: the result and the flags are the same); any other goes through
 * x16.  dst may be A64_ZR when flags is set and A64_SP only when it is not;
 * src may be A64_SP only in the immediate form.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; ADD, ADDS, SUB, SUBS (immediate), 0x11000000,
 * 0x31000000, 0x51000000, 0x71000000 with sf at bit 31 and imm12 at bit 10;
 * (shifted register), 0x0b000000, 0x2b000000, 0x4b000000, 0x6b000000).
 */
static void
a64_add_imm(
	struct vm_masm *m,
	uint32_t size,
	int subtract,
	int flags,
	unsigned dst,
	unsigned src,
	int32_t value)
{
	uint32_t opcode;
	int64_t magnitude;
	int negated;

	/* A negative value is the other operation on its magnitude. */
	magnitude = value;
	negated = 0;
	if (magnitude < 0) {
		magnitude = -magnitude;
		negated = 1;
	}

	/* The immediate form. */
	if (magnitude <= A64_IMM12_MAX) {
		opcode = 0x11000000U;
		if ((subtract != 0) != (negated != 0))
			opcode = 0x51000000U;
		if (flags != 0)
			opcode |= 0x20000000U;
		a64_emit(m, size | opcode | ((uint32_t)magnitude << 10) | (src << 5) | dst);
		return;
	}

	/* The value in x16, sign-extended to the operation's size, then the register form. */
	a64_mov_imm(m, size, A64_X16, (uint64_t)(int64_t)value);
	opcode = 0x0b000000U;
	if (subtract != 0)
		opcode = 0x4b000000U;
	if (flags != 0)
		opcode |= 0x20000000U;
	a64_emit(m, size | opcode | (A64_X16 << 16) | (src << 5) | dst);
}

/*
 * Gives the N, immr and imms fields of a logical instruction's immediate for
 * value, or 0 when the value is no such immediate.  The values are constants
 * of 32 bits sign-extended to 64: none but 0 and -1 repeats a smaller element
 * than the 64 bits, so a value is an immediate when it is a rotated run of
 * ones across the 64 bits (not all zeros and not all ones).
 * Procedure referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; DecodeBitMasks: with N 1 the element is 64 bits,
 * imms is the number of ones less 1 and immr the rotation to the right).
 */
static int
a64_bitmask(
	uint64_t value,
	uint32_t *fields)
{
	uint64_t run;
	uint64_t rotated;
	unsigned ones;
	unsigned rotation;
	unsigned i;

	/* All zeros and all ones are no immediate. */
	if (value == 0U || value == UINT64_MAX)
		return 0;

	/* The ones of the value, as a run at the bottom. */
	ones = 0U;
	for (i = 0; i < 64U; i++) {
		if ((value & (UINT64_C(1) << i)) != 0U)
			ones++;
	}
	run = (UINT64_C(1) << ones) - 1U;

	/* The rotation to the right that makes the value of the run. */
	for (rotation = 0; rotation < 64U; rotation++) {
		rotated = run;
		if (rotation != 0U)
			rotated = (run >> rotation) | (run << (64U - rotation));
		if (rotated != value)
			continue;

		/* N at bit 22, immr at bit 16, imms at bit 10. */
		*fields = (UINT32_C(1) << 22) | ((uint32_t)rotation << 16) | ((uint32_t)(ones - 1U) << 10);
		return 1;
	}

	/* The ones are not one run. */
	return 0;
}

/*
 * Writes a logical operation of 64 bits on a register and a sign-extended
 * constant: the immediate form where the constant is a bitmask immediate, the
 * register form through x16 where it is not.
 */
static void
a64_logical_imm(
	struct vm_masm *m,
	uint32_t immediate,
	uint32_t registers,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	uint64_t wide;
	uint32_t fields;
	unsigned d;
	unsigned s;
	int fits;

	/* The physical registers. */
	d = a64_reg(m, dst);
	s = a64_reg(m, a);

	/* The constant as 64 bits, in the immediate form where it fits one. */
	wide = (uint64_t)(int64_t)value;
	fields = 0U;
	fits = a64_bitmask(wide, &fields);
	if (fits != 0) {
		a64_emit(m, immediate | fields | (s << 5) | d);
		return;
	}

	/* Through x16. */
	a64_mov_imm(m, A64_X, A64_X16, wide);
	a64_emit(m, registers | (A64_X16 << 16) | (s << 5) | d);
}

/*
 * Writes a bitfield move (UBFM or SBFM of 64 bits) with immr and imms.
 */
static void
a64_bitfield(
	struct vm_masm *m,
	uint32_t opcode,
	unsigned dst,
	unsigned src,
	unsigned rotate,
	unsigned top)
{
	a64_emit(m, opcode | (rotate << 16) | (top << 10) | (src << 5) | dst);
}

/*
 * Writes a load or a store of rt at rn (a register or the stack pointer) plus
 * disp, whose access is 1 << scale bytes: the unsigned offset where disp is a
 * multiple of the access within 12 bits of them, the unscaled one for -256 to
 * 255, else disp in x17 as a register offset.
 */
static void
a64_mem(
	struct vm_masm *m,
	uint32_t unscaled,
	unsigned scale,
	unsigned rt,
	unsigned rn,
	int64_t disp)
{
	int64_t size;

	/* The scaled unsigned offset. */
	size = (int64_t)1 << scale;
	if (disp >= 0 && disp % size == 0 && disp / size <= A64_IMM12_MAX) {
		a64_emit(m, unscaled | A64_FORM_UNSIGNED | ((uint32_t)(disp / size) << 10) | (rn << 5) | rt);
		return;
	}

	/* The signed offset of 9 bits. */
	if (disp >= -256 && disp <= 255) {
		a64_emit(m, unscaled | ((uint32_t)(disp & 0x1ff) << 12) | (rn << 5) | rt);
		return;
	}

	/*
	 * Any other through x17.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; Loads and stores, register offset: Rm at bit 16,
	 * option 011 (LSL) at bit 13, S at bit 12, bits 11-10 10).
	 */
	a64_mov_imm(m, A64_X, A64_X17, (uint64_t)disp);
	a64_emit(m, unscaled | A64_FORM_REGISTER | (A64_X17 << 16) | (rn << 5) | rt);
}

/*
 * Writes a load or a store of 64 bits at base plus index shifted left by shift
 * (0 to 3) plus disp.
 */
static void
a64_index(
	struct vm_masm *m,
	uint32_t unscaled,
	enum vm_masm_reg reg,
	enum vm_masm_reg base,
	enum vm_masm_reg index,
	unsigned shift,
	int32_t disp)
{
	unsigned r;
	unsigned b;
	unsigned i;
	uint32_t shifted;

	/* The physical registers. */
	r = a64_reg(m, reg);
	b = a64_reg(m, base);
	i = a64_reg(m, index);

	/* A scale past the largest the callers name. */
	if (shift > 3U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* With no displacement the register offset gives an unshifted index or one shifted by 3. */
	if (disp == 0 && (shift == 0U || shift == 3U)) {
		shifted = 0U;
		if (shift == 3U)
			shifted = A64_FORM_SHIFTED;
		a64_emit(m, unscaled | A64_FORM_REGISTER | shifted | (i << 16) | (b << 5) | r);
		return;
	}

	/*
	 * add x16, base, index, lsl shift, then the access at x16 plus disp.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; ADD (shifted register), LSL with imm6 at bit
	 * 10).
	 */
	a64_emit(m, 0x8b000000U | (i << 16) | ((uint32_t)shift << 10) | (b << 5) | A64_X16);
	a64_mem(m, unscaled, 3U, r, A64_X16, disp);
}

/*
 * Writes a branch (B.cond or B) that waits for label.
 */
static void
a64_to_label(
	struct vm_masm *m,
	uint32_t opcode,
	uint32_t kind,
	vm_masm_label label)
{
	uint32_t at;

	/* The instruction with its field zero, which the finish fills. */
	at = (uint32_t)vm_masm_offset(m);
	a64_emit(m, opcode);
	vm_masm_wait(m, label, at, kind);
}

/*
 * Writes a conditional branch to label.
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487; B.cond, 0x54000000 with imm19 at bit 5 and cond at
 * bit 0).
 */
static void
a64_jcc(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	vm_masm_label label)
{
	/* Not a condition. */
	if ((unsigned)cond >= (unsigned)VM_MASM_COND_COUNT) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* b.cond label. */
	a64_to_label(m, 0x54000000U | a64_conditions[cond], A64_FIXUP_IMM19, label);
}

/*
 * Writes a three-register operation on doubles.
 */
static void
a64_farith(
	struct vm_masm *m,
	uint32_t opcode,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	unsigned d;
	unsigned s;
	unsigned t;

	/* The physical registers. */
	d = a64_freg(m, dst);
	s = a64_freg(m, a);
	t = a64_freg(m, b);

	/* op d, s, t. */
	a64_emit(m, opcode | (t << 16) | (s << 5) | d);
}

/*
 * Writes a comparison of two double registers by opcode (FCMP of doubles or of
 * singles) and the branch of cond.
 */
static void
a64_fbranch(
	struct vm_masm *m,
	uint32_t opcode,
	enum vm_masm_fcond cond,
	enum vm_masm_freg a,
	enum vm_masm_freg b,
	vm_masm_label label)
{
	unsigned s;
	unsigned t;

	/* The physical registers. */
	s = a64_freg(m, a);
	t = a64_freg(m, b);

	/* Not a condition. */
	if ((unsigned)cond >= (unsigned)VM_MASM_FCOND_COUNT) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/*
	 * fcmp a, b, by the opcode, then b.cond label.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; FCMP with Rm at bit 16, Rn at bit 5; the
	 * unordered result sets C and V).
	 */
	a64_emit(m, opcode | (t << 16) | (s << 5));
	a64_to_label(m, 0x54000000U | a64_fconditions[cond], A64_FIXUP_IMM19, label);
}

/* Writes an operation on one double or single register. */
static void
a64_funary(
	struct vm_masm *m,
	uint32_t opcode,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = a64_freg(m, dst);
	s = a64_freg(m, a);

	/* op d, s. */
	a64_emit(m, opcode | (s << 5) | d);
}

/*
 * Moves the register arguments of a call into x0 to x3 as one parallel move.
 *
 * The only virtual register that is also an argument register is RET (x0), so
 * a move can lose a value another one needs only when it writes x0: the moves
 * into x1 to x3 come first and the move into x0 last.
 */
static void
a64_arguments_move(
	struct vm_masm *m,
	uint32_t count,
	const struct vm_masm_arg *args)
{
	uint32_t i;
	unsigned s;

	/* Checks each argument's kind and writes the moves into x1 to x3. */
	for (i = 0; i < count; i++) {
		if (args[i].kind != VM_MASM_ARG_REG && args[i].kind != VM_MASM_ARG_IMM &&
		    args[i].kind != VM_MASM_ARG_SCRATCH && args[i].kind != VM_MASM_ARG_LOCAL) {
			/* Not a kind of argument. */
			vm_masm_fail(m, EINVAL);
			return;
		}
		if (i == 0U || args[i].kind != VM_MASM_ARG_REG)
			continue;
		s = a64_reg(m, args[i].reg);
		if (s != i)
			a64_mov_reg(m, A64_X, i, s);
	}

	/* The move into x0, once every other one has read it. */
	if (count > 0U && args[0].kind == VM_MASM_ARG_REG) {
		s = a64_reg(m, args[0].reg);
		if (s != A64_X0)
			a64_mov_reg(m, A64_X, A64_X0, s);
	}
}

#endif
