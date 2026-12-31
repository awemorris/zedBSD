/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The macro assembler's riscv64 machine (RV64GC, the LP64D calling
 * convention, zedBSD).
 *
 * The fixed registers are callee-saved ones (RUN s1, REGS s2, CONSTS s3,
 * TAG s4), so they survive the C calls; the temporaries are caller-saved
 * (T0 to T5 are t0 to t5) and RET is a0, which is no temporary's other name.
 * t6, a4 and a5 belong to this file: t6 is a far address or a comparison's
 * sign-extended operand, a4 and a5 a second operand and a result on the way.
 * F0 to F3 are ft0 to ft3 (f0 to f3).  The ABI's argument registers a0 to
 * a3 are written only in the call.  a4 and a5 are the ABI's fifth and sixth
 * argument registers: a call of more than four arguments would clash.
 *
 * The entry builds the ABI's frame record with s0, keeps the fixed
 * registers and two scratch slots of 8 bytes at the bottom of a 64-byte
 * frame, so the stack is aligned to 16 bytes at every call the code makes.
 *
 * A C function is called with jal to its entry of a relay
 * (vm_masm_relay) near the code, which jumps on with a single indirect jump
 * per function, so that the machine's small predictor of indirect jumps sees
 * one place per function; the relay writes no link register and t6 is no
 * link register, so the return of the called function is predicted as after a
 * direct call.
 *
 * Every instruction is 32 bits (no compressed ones).  A conditional branch
 * reaches 4 KiB only: one to a label marked far (vm_masm_far_labels), or to
 * one bound farther behind, is the inverted branch over a jump of 1 MiB.
 * One that was taken for near and is not is E2BIG at the finish.
 */

#include "masm.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#if VM_MASM_ARCH == VM_MASM_ARCH_RISCV64

/*
 * The physical registers, by their numbers in the encodings.
 * Values referenced: RISC-V ELF psABI Specification 1.0 (Integer Register
 * Convention: zero x0, ra x1, sp x2, t0-t2 x5-x7, s0 x8, s1 x9, a0-a5
 * x10-x15, s2-s4 x18-x20, t3-t6 x28-x31).
 */
#define RV_ZERO		0U
#define RV_RA		1U
#define RV_SP		2U
#define RV_T0		5U
#define RV_T1		6U
#define RV_T2		7U
#define RV_S0		8U
#define RV_S1		9U
#define RV_A0		10U
#define RV_A1		11U
#define RV_A2		12U
#define RV_A3		13U
#define RV_A4		14U
#define RV_A5		15U
#define RV_S2		18U
#define RV_S3		19U
#define RV_S4		20U
#define RV_T3		28U
#define RV_T4		29U
#define RV_T5		30U
#define RV_T6		31U

/*
 * The major opcodes this file writes.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I:
 * Unprivileged ISA, version 20240411 (RV32/64G Instruction Set Listings).
 */
#define RV_OP_LOAD	0x03U
#define RV_OP_LOAD_FP	0x07U
#define RV_OP_IMM	0x13U
#define RV_OP_IMM_32	0x1bU
#define RV_OP_STORE	0x23U
#define RV_OP_STORE_FP	0x27U
#define RV_OP_REG	0x33U
#define RV_OP_LUI	0x37U
#define RV_OP_REG_32	0x3bU
#define RV_OP_FP	0x53U
#define RV_OP_BRANCH	0x63U
#define RV_OP_JALR	0x67U
#define RV_OP_JAL	0x6fU

/*
 * The funct3 fields of the integer operations, the loads, the stores and
 * the branches, and the funct7 of a subtraction, an arithmetic shift and
 * the M extension.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (RV32I Base, RV64I Base and M Extension listings).
 */
#define RV_F3_ADD	0U
#define RV_F3_SLL	1U
#define RV_F3_XOR	4U
#define RV_F3_SR	5U
#define RV_F3_OR	6U
#define RV_F3_AND	7U
#define RV_F3_DIV	4U
#define RV_F3_DIVU	5U
#define RV_F3_REM	6U
#define RV_F3_REMU	7U
#define RV_F3_B		0U
#define RV_F3_W		2U
#define RV_F3_D		3U
#define RV_F3_BU	4U
#define RV_F3_WU	6U
#define RV_F3_BEQ	0U
#define RV_F3_BNE	1U
#define RV_F3_BLT	4U
#define RV_F3_BGE	5U
#define RV_F3_BLTU	6U
#define RV_F3_BGEU	7U
#define RV_F7_SUB	0x20U
#define RV_F7_MULDIV	0x01U
#define RV_IMM_SRAI	0x400

/*
 * The funct7 and funct3 fields of the double operations; 7 in the rounding
 * mode field takes the dynamic one (round to nearest even), 1 rounds
 * towards zero.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 ("D" Standard Extension, RV32D/RV64D listings).
 */
#define RV_F7_FADD	0x01U
#define RV_F7_FSUB	0x05U
#define RV_F7_FMUL	0x09U
#define RV_F7_FDIV	0x0dU
#define RV_F7_FSGNJ	0x11U
#define RV_F7_FCMP	0x51U
#define RV_F7_FCVT_W	0x61U
#define RV_F7_FCVT_D	0x69U
#define RV_F7_FMV_X	0x71U
#define RV_F7_FMV_D	0x79U
#define RV_RM_NEAREST	0U
#define RV_RM_ZERO	1U
#define RV_RM_DYNAMIC	7U
#define RV_F3_FSGNJN	1U
#define RV_F3_FLE	0U
#define RV_F3_FLT	1U
#define RV_F3_FEQ	2U

/*
 * The funct7 fields of the single operations, whose funct3 are the double
 * ones', the square roots of both widths and the move of a single's bits to
 * an integer register.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 ("F" and "D" Standard Extensions, RV32F/RV64F and RV32D/RV64D
 * listings).
 */
#define RV_F7_FADD_S	0x00U
#define RV_F7_FSUB_S	0x04U
#define RV_F7_FMUL_S	0x08U
#define RV_F7_FDIV_S	0x0cU
#define RV_F7_FSQRT_S	0x2cU
#define RV_F7_FSQRT_D	0x2dU
#define RV_F7_FCMP_S	0x50U
#define RV_F7_FMV_X_W	0x70U

/*
 * The funct7 fields of the conversions between the two widths and of a
 * conversion to a single; a conversion's rs2 field names the other type (0 a
 * single or a 32-bit integer, 1 a double, 2 a 64-bit integer).
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 ("F" and "D" Standard Extensions, RV32F/RV64F and RV32D/RV64D
 * listings).
 */
#define RV_F7_FCVT_S_D	0x20U
#define RV_F7_FCVT_D_S	0x21U
#define RV_F7_FCVT_S	0x68U
#define RV_FMT_S	0U
#define RV_FMT_D	1U
#define RV_INT_L	2U

/* The kinds of waiting place: a B-type branch's offset, or a J-type jump's. */
#define RV_FIXUP_BRANCH	1U
#define RV_FIXUP_JUMP	2U

/*
 * How far a B-type branch and a J-type jump reach.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (Conditional Branches: +-4 KiB; JAL: +-1 MiB, both in steps of 2).
 */
#define RV_BRANCH_MIN	(-4096)
#define RV_BRANCH_MAX	4094
#define RV_JUMP_MIN	(-1048576)
#define RV_JUMP_MAX	1048574

/*
 * The most machine code of one unit: what a jump reaches, less the room for
 * the relay the unit's calls go through, which lies before it.
 */
#define RV_CODE_MAX	((size_t)1U * 1024U * 1024U - VM_MASM_RELAY_ROOM)

/* The bytes of one entry of a relay, in its near form and its far one. */
#define RV_RELAY_NEAR	8U
#define RV_RELAY_FAR	VM_MASM_RELAY_ENTRY_MAX

/* The instructions the relay is made of besides the ones riscv_li writes. */
#define RV_OP_AUIPC	0x17U
#define RV_NOP		0x13U
#define RV_EBREAK	0x00100073U

/*
 * The distance a cold path may be from the oldest branch to it: below the
 * branch's 4 KiB, with room for the jump around an island.
 */
#define RV_ISLAND_REACH	3584U

/* The offset of a label that is not bound yet (masm.h's labels). */
#define RV_UNBOUND	UINT32_MAX

/* The native frame: ra and s0 at the top (the frame record), s1 to s4, the two scratch slots at the bottom. */
#define RV_FRAME_BYTES	64

/*
 * The most locals and the entry's frame stay below a page; their bytes, and
 * the farthest local's offset, fit the signed 12 bits of one addi, load or
 * store.
 */
_Static_assert(8U * VM_MASM_LOCALS_MAX + RV_FRAME_BYTES < 4096U, "the locals and an entry's frame fit a page");
_Static_assert(((8U * VM_MASM_LOCALS_MAX + 15U) & ~15U) <= 2047U, "the locals' bytes fit an immediate");
_Static_assert(VM_MASM_LOCAL_AT(VM_MASM_LOCALS_MAX - 1U) <= 2047U, "a local's offset fits an immediate");

/* The callee-saved registers the entry stores, from the top of the frame down. */
static const unsigned char riscv_saved[] = {
	RV_RA,
	RV_S0,
	RV_S1,
	RV_S2,
	RV_S3,
	RV_S4
};

/* The physical register of each virtual one. */
static const unsigned char riscv_registers[VM_MASM_REG_COUNT] = {
	RV_S1,	/* VM_MASM_RUN */
	RV_S2,	/* VM_MASM_REGS */
	RV_S3,	/* VM_MASM_CONSTS */
	RV_S4,	/* VM_MASM_TAG */
	RV_T0,	/* VM_MASM_T0 */
	RV_T1,	/* VM_MASM_T1 */
	RV_T2,	/* VM_MASM_T2 */
	RV_T3,	/* VM_MASM_T3 */
	RV_T4,	/* VM_MASM_T4 */
	RV_T5,	/* VM_MASM_T5 */
	RV_A0	/* VM_MASM_RET */
};

/* The funct3 of each division, in the order of enum vm_masm_division. */
static const unsigned char riscv_divisions[VM_MASM_DIVISION_COUNT] = {
	RV_F3_DIV,	/* VM_MASM_DIVS */
	RV_F3_DIVU,	/* VM_MASM_DIVU */
	RV_F3_REM,	/* VM_MASM_REMS */
	RV_F3_REMU	/* VM_MASM_REMU */
};

/*
 * The branch of each comparison: its funct3, and whether its operands go
 * the other way round (riscv64 has no "greater" or "less or equal").
 */
static const unsigned char riscv_condition_funct3[VM_MASM_COND_COUNT] = {
	RV_F3_BEQ,	/* VM_MASM_EQ */
	RV_F3_BNE,	/* VM_MASM_NE */
	RV_F3_BLT,	/* VM_MASM_LTS */
	RV_F3_BGE,	/* VM_MASM_LES: b >= a */
	RV_F3_BLT,	/* VM_MASM_GTS: b < a */
	RV_F3_BGE,	/* VM_MASM_GES */
	RV_F3_BLTU,	/* VM_MASM_LTU */
	RV_F3_BGEU,	/* VM_MASM_LEU: b >= a */
	RV_F3_BLTU,	/* VM_MASM_GTU: b < a */
	RV_F3_BGEU	/* VM_MASM_GEU */
};
static const unsigned char riscv_condition_swapped[VM_MASM_COND_COUNT] = {
	0, 0, 0, 1, 1, 0, 0, 1, 1, 0
};

/* The funct7 of each arithmetic operation of two singles, in the order of enum vm_masm_arithmetic. */
static const unsigned char riscv_single_funct7[VM_MASM_ARITHMETIC_COUNT] = {
	RV_F7_FADD_S,	/* VM_MASM_FADD */
	RV_F7_FSUB_S,	/* VM_MASM_FSUB */
	RV_F7_FMUL_S,	/* VM_MASM_FMUL */
	RV_F7_FDIV_S	/* VM_MASM_FDIV */
};

static unsigned riscv_reg(struct vm_masm *m, enum vm_masm_reg reg);
static unsigned riscv_freg(struct vm_masm *m, enum vm_masm_freg reg);
static void riscv_r(struct vm_masm *m, unsigned opcode, unsigned funct3, unsigned funct7, unsigned rd, unsigned rs1, unsigned rs2);
static void riscv_i(struct vm_masm *m, unsigned opcode, unsigned funct3, unsigned rd, unsigned rs1, int32_t imm);
static void riscv_s(struct vm_masm *m, unsigned opcode, unsigned funct3, unsigned rs2, unsigned rs1, int32_t imm);
static uint32_t riscv_branch_word(unsigned funct3, unsigned rs1, unsigned rs2, int32_t offset);
static uint32_t riscv_jump_word(unsigned rd, int32_t offset);
static int riscv_fits12(int64_t value);
static int32_t riscv_low12(int64_t value);
static void riscv_li(struct vm_masm *m, unsigned rd, int64_t value);
static void riscv_move(struct vm_masm *m, unsigned rd, unsigned rs);
static unsigned riscv_address(struct vm_masm *m, unsigned base, int32_t disp, int32_t *offset);
static int riscv_aligned(struct vm_masm *m, unsigned funct3, int32_t disp);
static void riscv_load(struct vm_masm *m, unsigned opcode, unsigned funct3, unsigned rd, unsigned base, int32_t disp);
static void riscv_store(struct vm_masm *m, unsigned funct3, unsigned rs, unsigned base, int32_t disp);
static unsigned riscv_index(struct vm_masm *m, unsigned base, unsigned index, unsigned shift);
static void riscv_op(struct vm_masm *m, unsigned funct3, unsigned funct7, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
static void riscv_op_imm(struct vm_masm *m, unsigned funct3, enum vm_masm_reg dst, enum vm_masm_reg a, int32_t value);
static void riscv_shift_imm(struct vm_masm *m, unsigned funct3, int32_t kind, enum vm_masm_reg dst, enum vm_masm_reg a, unsigned count);
static void riscv_zext(struct vm_masm *m, unsigned rd, unsigned rs);
static void riscv_rotate(struct vm_masm *m, unsigned opcode, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg count);
static void riscv_op32(struct vm_masm *m, unsigned opcode, unsigned funct3, unsigned funct7, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
static void riscv_overflow(struct vm_masm *m, unsigned funct7, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b, vm_masm_label label);
static void riscv_jump_to(struct vm_masm *m, vm_masm_label label);
static int riscv_is_far(const struct vm_masm *m, vm_masm_label label);
static void riscv_branch_to(struct vm_masm *m, unsigned funct3, unsigned rs1, unsigned rs2, vm_masm_label label);
static void riscv_compare(struct vm_masm *m, enum vm_masm_cond cond, unsigned rs1, unsigned rs2, vm_masm_label label);
static void riscv_farith(struct vm_masm *m, unsigned funct7, enum vm_masm_freg dst, enum vm_masm_freg a, enum vm_masm_freg b);
static void riscv_fbranch(struct vm_masm *m, unsigned funct7, enum vm_masm_fcond cond, enum vm_masm_freg a, enum vm_masm_freg b, vm_masm_label label);
static void riscv_fsqrt(struct vm_masm *m, unsigned funct7, enum vm_masm_freg dst, enum vm_masm_freg a);
static int riscv_call_args(struct vm_masm *m, uint32_t count, const struct vm_masm_arg *args);
static int riscv_pair_reaches(uint64_t from, uint64_t to);
static void riscv_relay_entry(struct vm_masm *m, uint64_t place, uint64_t address, int use_far);

/*
 * Gives the most machine code of one unit.
 */
size_t
vm_masm_code_max(void)
{
	return RV_CODE_MAX;
}

/*
 * Gives the distance a conditional branch to a cold path surely reaches: a
 * B-type branch's 4 KiB with room to spare, so the driver writes the cold
 * paths in islands.
 */
uint32_t
vm_masm_island_reach(void)
{
	return RV_ISLAND_REACH;
}

/*
 * Resolves one waiting place: puts the offset from the instruction to the
 * label into its immediate field.
 */
int
vm_masm_arch_patch(
	struct vm_masm *m,
	const struct vm_masm_fixup *fixup,
	uint32_t target)
{
	int64_t distance;
	uint32_t word;
	uint32_t fields;

	/* A place outside the code is a misuse. */
	if ((size_t)fixup->at + 4U > m->size)
		return EINVAL;

	/* The instruction written there, its immediate 0. */
	word = (uint32_t)m->bytes[fixup->at] |
	    ((uint32_t)m->bytes[fixup->at + 1U] << 8) |
	    ((uint32_t)m->bytes[fixup->at + 2U] << 16) |
	    ((uint32_t)m->bytes[fixup->at + 3U] << 24);

	/* The offset counts from the instruction's own address. */
	distance = (int64_t)target - (int64_t)fixup->at;

	/* The immediate of its kind, within its reach. */
	switch (fixup->kind) {
	case RV_FIXUP_BRANCH:
		if (distance < RV_BRANCH_MIN || distance > RV_BRANCH_MAX)
			return E2BIG;
		fields = riscv_branch_word(0, 0, 0, (int32_t)distance);
		break;
	case RV_FIXUP_JUMP:
		if (distance < RV_JUMP_MIN || distance > RV_JUMP_MAX)
			return E2BIG;
		fields = riscv_jump_word(0, (int32_t)distance);
		break;
	default:
		return EINVAL;
	}

	/* The opcode is in both: only the immediate's bits are added. */
	vm_masm_patch32(m, fixup->at, word | fields);
	return m->error;
}

/*
 * Writes a unit's entry, called from C as entry(run, registers, consts,
 * target): it builds the native frame, sets the fixed registers and jumps to
 * target.
 */
void
vm_masm_prologue(
	struct vm_masm *m)
{
	size_t i;
	int32_t offset;

	/* addi sp, sp, -64: the frame, before anything is stored in it. */
	riscv_i(m, RV_OP_IMM, RV_F3_ADD, RV_SP, RV_SP, -RV_FRAME_BYTES);

	/* sd reg, 56(sp) downwards: ra and s0 at the top, then the registers the fixed ones live in. */
	m->saved = 0;
	offset = RV_FRAME_BYTES;
	for (i = 0; i < sizeof(riscv_saved) / sizeof(riscv_saved[0]); i++) {
		offset -= 8;
		riscv_s(m, RV_OP_STORE, RV_F3_D, riscv_saved[i], RV_SP, offset);
		m->saved |= 1U << riscv_saved[i];
	}

	/*
	 * addi s0, sp, 64: the frame pointer is the stack pointer of the call,
	 * with ra and the caller's s0 below it.
	 * Procedure referenced: RISC-V ELF psABI Specification 1.0 (Frame Pointer
	 * Convention).
	 */
	riscv_i(m, RV_OP_IMM, RV_F3_ADD, RV_S0, RV_SP, RV_FRAME_BYTES);

	/* The fixed registers: run, registers, the constant table and the tag. */
	riscv_move(m, RV_S1, RV_A0);
	riscv_move(m, RV_S2, RV_A1);
	riscv_move(m, RV_S3, RV_A2);
	riscv_li(m, RV_S4, (int64_t)VM_MASM_TAG_VALUE);

	/* jr a3 (jalr zero, 0(a3)): to the instruction the entry was asked for. */
	riscv_i(m, RV_OP_JALR, 0, RV_ZERO, RV_A3, 0);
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
	size_t i;
	int32_t offset;

	/* The exit's label. */
	vm_masm_bind(m, exit);

	/* ld reg, 56(sp) downwards: the registers the entry stored. */
	offset = RV_FRAME_BYTES;
	for (i = 0; i < sizeof(riscv_saved) / sizeof(riscv_saved[0]); i++) {
		offset -= 8;
		if ((m->saved & (1U << riscv_saved[i])) != 0U)
			riscv_i(m, RV_OP_LOAD, RV_F3_D, riscv_saved[i], RV_SP, offset);
	}

	/* addi sp, sp, 64; ret (jalr zero, 0(ra)). */
	riscv_i(m, RV_OP_IMM, RV_F3_ADD, RV_SP, RV_SP, RV_FRAME_BYTES);
	riscv_i(m, RV_OP_JALR, 0, RV_ZERO, RV_RA, 0);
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
	d = riscv_reg(m, dst);
	s = riscv_reg(m, src);

	/* The same register needs no instruction. */
	if (d == s)
		return;

	/* mv dst, src. */
	riscv_move(m, d, s);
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
	d = riscv_reg(m, dst);

	/* The instructions that build the value. */
	riscv_li(m, d, value);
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
	d = riscv_reg(m, dst);

	/* The sign-extended value. */
	riscv_li(m, d, (int64_t)value);
}

/*
 * Loads 64 bits from base plus disp (ld).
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
	d = riscv_reg(m, dst);
	b = riscv_reg(m, base);

	/* ld dst, disp(base). */
	riscv_load(m, RV_OP_LOAD, RV_F3_D, d, b, disp);
}

/*
 * Loads 32 bits from base plus disp, zero-extended (lwu).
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
	d = riscv_reg(m, dst);
	b = riscv_reg(m, base);

	/* lwu dst, disp(base). */
	riscv_load(m, RV_OP_LOAD, RV_F3_WU, d, b, disp);
}

/*
 * Loads 32 bits from base plus disp, sign-extended (lw).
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
	d = riscv_reg(m, dst);
	b = riscv_reg(m, base);

	/* lw dst, disp(base). */
	riscv_load(m, RV_OP_LOAD, RV_F3_W, d, b, disp);
}

/*
 * Loads 8 bits from base plus disp, zero-extended (lbu).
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
	d = riscv_reg(m, dst);
	b = riscv_reg(m, base);

	/* lbu dst, disp(base). */
	riscv_load(m, RV_OP_LOAD, RV_F3_BU, d, b, disp);
}

/*
 * Stores 64 bits at base plus disp (sd).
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
	s = riscv_reg(m, src);
	b = riscv_reg(m, base);

	/* sd src, disp(base). */
	riscv_store(m, RV_F3_D, s, b, disp);
}

/*
 * Stores the low 32 bits of src at base plus disp (sw).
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
	s = riscv_reg(m, src);
	b = riscv_reg(m, base);

	/* sw src, disp(base). */
	riscv_store(m, RV_F3_W, s, b, disp);
}

/*
 * Stores the low 8 bits of src at base plus disp (sb).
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
	s = riscv_reg(m, src);
	b = riscv_reg(m, base);

	/* sb src, disp(base). */
	riscv_store(m, RV_F3_B, s, b, disp);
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
	b = riscv_reg(m, base);

	/* Zero is in the zero register; any other value is built in a4. */
	s = RV_ZERO;
	if (value != 0) {
		s = RV_A4;
		riscv_li(m, s, (int64_t)value);
	}

	/* sw s, disp(base). */
	riscv_store(m, RV_F3_W, s, b, disp);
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
	b = riscv_reg(m, base);

	/* Zero is in the zero register; any other value is built in a4. */
	s = RV_ZERO;
	if (value != 0) {
		s = RV_A4;
		riscv_li(m, s, (int64_t)value);
	}

	/* sb s, disp(base). */
	riscv_store(m, RV_F3_B, s, b, disp);
}

/*
 * Loads 64 bits from base plus index shifted left by shift (0 to 3) plus
 * disp.  disp is checked (riscv_aligned); that base plus the shifted index
 * is a multiple of 8 is the template's to keep, as only the run knows it.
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
	unsigned d;
	unsigned b;
	unsigned i;
	unsigned address;

	/* The physical registers. */
	d = riscv_reg(m, dst);
	b = riscv_reg(m, base);
	i = riscv_reg(m, index);

	/* A scale the masm does not take. */
	if (shift > 3U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* ld dst, disp(base + index * scale). */
	address = riscv_index(m, b, i, shift);
	riscv_load(m, RV_OP_LOAD, RV_F3_D, d, address, disp);
}

/*
 * Stores 64 bits at base plus index shifted left by shift (0 to 3) plus
 * disp.  disp is checked (riscv_aligned); that base plus the shifted index
 * is a multiple of 8 is the template's to keep, as only the run knows it.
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
	unsigned s;
	unsigned b;
	unsigned i;
	unsigned address;

	/* The physical registers. */
	s = riscv_reg(m, src);
	b = riscv_reg(m, base);
	i = riscv_reg(m, index);

	/* A scale the masm does not take. */
	if (shift > 3U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* sd src, disp(base + index * scale). */
	address = riscv_index(m, b, i, shift);
	riscv_store(m, RV_F3_D, s, address, disp);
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
	d = riscv_reg(m, dst);

	/* A slot the frame does not have. */
	if (slot >= VM_MASM_SCRATCH_SLOTS) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* ld dst, 8 * slot(sp). */
	riscv_i(m, RV_OP_LOAD, RV_F3_D, d, RV_SP, (int32_t)VM_MASM_SCRATCH_AT(slot));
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
	s = riscv_reg(m, src);

	/* A slot the frame does not have. */
	if (slot >= VM_MASM_SCRATCH_SLOTS) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* sd src, 8 * slot(sp). */
	riscv_s(m, RV_OP_STORE, RV_F3_D, s, RV_SP, (int32_t)VM_MASM_SCRATCH_AT(slot));
}

/*
 * Takes the locals: moves sp down by their bytes.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (RV64I ADDI, SUB; a 12-bit immediate).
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

	/* addi sp, sp, -bytes: the bytes of every count fit the immediate. */
	riscv_i(m, RV_OP_IMM, RV_F3_ADD, RV_SP, RV_SP, -(int32_t)bytes);
}

/*
 * Gives the locals back: moves sp up by their bytes.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (RV64I ADDI, ADD).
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

	/* addi sp, sp, bytes: the bytes of every count fit the immediate. */
	riscv_i(m, RV_OP_IMM, RV_F3_ADD, RV_SP, RV_SP, (int32_t)bytes);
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
	d = riscv_reg(m, dst);

	/* A slot the unit has not taken. */
	taken = vm_masm_local_taken(m, (int64_t)slot);
	if (!taken)
		return;

	/* ld d, local(sp). */
	riscv_load(m, RV_OP_LOAD, RV_F3_D, d, RV_SP, (int32_t)VM_MASM_LOCAL_AT(slot));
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
	s = riscv_reg(m, src);

	/* A slot the unit has not taken. */
	taken = vm_masm_local_taken(m, (int64_t)slot);
	if (!taken)
		return;

	/* sd s, local(sp). */
	riscv_store(m, RV_F3_D, s, RV_SP, (int32_t)VM_MASM_LOCAL_AT(slot));
}

/*
 * Adds two registers' 64 bits (add).
 */
void
vm_masm_add(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op(m, RV_F3_ADD, 0, dst, a, b);
}

/*
 * Subtracts b from a in 64 bits (sub).
 */
void
vm_masm_sub(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op(m, RV_F3_ADD, RV_F7_SUB, dst, a, b);
}

/*
 * Ands two registers' 64 bits (and).
 */
void
vm_masm_and(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op(m, RV_F3_AND, 0, dst, a, b);
}

/*
 * Ors two registers' 64 bits (or).
 */
void
vm_masm_or(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op(m, RV_F3_OR, 0, dst, a, b);
}

/*
 * Exclusive-ors two registers' 64 bits (xor).
 */
void
vm_masm_xor(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op(m, RV_F3_XOR, 0, dst, a, b);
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
	riscv_op_imm(m, RV_F3_ADD, dst, a, value);
}

/*
 * Ands a register's 64 bits with a sign-extended constant.
 */
void
vm_masm_andi(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	riscv_op_imm(m, RV_F3_AND, dst, a, value);
}

/*
 * Ors a register's 64 bits with a sign-extended constant.
 */
void
vm_masm_ori(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	riscv_op_imm(m, RV_F3_OR, dst, a, value);
}

/*
 * Exclusive-ors a register's 64 bits with a sign-extended constant.
 */
void
vm_masm_xori(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	riscv_op_imm(m, RV_F3_XOR, dst, a, value);
}

/*
 * Shifts a register's 64 bits left by a constant (slli).
 */
void
vm_masm_shli(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	unsigned count)
{
	riscv_shift_imm(m, RV_F3_SLL, 0, dst, a, count);
}

/*
 * Shifts a register's 64 bits right by a constant, with zeros (srli).
 */
void
vm_masm_shri(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	unsigned count)
{
	riscv_shift_imm(m, RV_F3_SR, 0, dst, a, count);
}

/*
 * Shifts a register's 64 bits right by a constant, with the sign (srai).
 */
void
vm_masm_sari(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	unsigned count)
{
	riscv_shift_imm(m, RV_F3_SR, RV_IMM_SRAI, dst, a, count);
}

/*
 * Multiplies a by b (mul).
 */
void
vm_masm_mul(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op(m, RV_F3_ADD, RV_F7_MULDIV, dst, a, b);
}

/*
 * Shifts a left by count's low 6 bits (sll).
 */
void
vm_masm_shl(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	riscv_op(m, RV_F3_SLL, 0, dst, a, count);
}

/*
 * Shifts a right by count's low 6 bits, with zeros (srl).
 */
void
vm_masm_shr(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	riscv_op(m, RV_F3_SR, 0, dst, a, count);
}

/*
 * Shifts a right by count's low 6 bits, with the sign (sra).
 */
void
vm_masm_sar(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	riscv_op(m, RV_F3_SR, RV_F7_SUB, dst, a, count);
}

/*
 * Rotates a right by count's low 6 bits (no Zbb).
 */
void
vm_masm_rotr(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	riscv_rotate(m, RV_OP_REG, dst, a, count);
}

/*
 * Adds two registers' low 32 bits (addw, then the high half cleared).
 */
void
vm_masm_add32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op32(m, RV_OP_REG_32, RV_F3_ADD, 0, dst, a, b);
}

/*
 * Subtracts b's low 32 bits from a's (subw).
 */
void
vm_masm_sub32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op32(m, RV_OP_REG_32, RV_F3_ADD, RV_F7_SUB, dst, a, b);
}

/*
 * Ands two registers' low 32 bits.
 */
void
vm_masm_and32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op32(m, RV_OP_REG, RV_F3_AND, 0, dst, a, b);
}

/*
 * Ors two registers' low 32 bits.
 */
void
vm_masm_or32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op32(m, RV_OP_REG, RV_F3_OR, 0, dst, a, b);
}

/*
 * Exclusive-ors two registers' low 32 bits.
 */
void
vm_masm_xor32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op32(m, RV_OP_REG, RV_F3_XOR, 0, dst, a, b);
}

/*
 * Shifts a's low 32 bits left by count's low 5 bits (sllw).
 */
void
vm_masm_shl32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	riscv_op32(m, RV_OP_REG_32, RV_F3_SLL, 0, dst, a, count);
}

/*
 * Shifts a's low 32 bits right by count's low 5 bits, with zeros (srlw).
 */
void
vm_masm_shr32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	riscv_op32(m, RV_OP_REG_32, RV_F3_SR, 0, dst, a, count);
}

/*
 * Shifts a's low 32 bits right by count's low 5 bits, with the sign (sraw).
 */
void
vm_masm_sar32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	riscv_op32(m, RV_OP_REG_32, RV_F3_SR, RV_F7_SUB, dst, a, count);
}

/*
 * Multiplies a's low 32 bits by b's (mulw).
 */
void
vm_masm_mul32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	riscv_op32(m, RV_OP_REG_32, RV_F3_ADD, RV_F7_MULDIV, dst, a, b);
}

/*
 * Rotates a's low 32 bits right by count's low 5 bits (no Zbb).
 */
void
vm_masm_rotr32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	riscv_rotate(m, RV_OP_REG_32, dst, a, count);
}

/*
 * Inverts a's low 32 bits (xori with -1, then the high half cleared).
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
	d = riscv_reg(m, dst);
	s = riscv_reg(m, a);

	/* not dst, a; then the high half cleared. */
	riscv_i(m, RV_OP_IMM, RV_F3_XOR, d, s, -1);
	riscv_zext(m, d, d);
}

/*
 * Copies a's low 32 bits with the high half cleared (slli and srli by 32).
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
	d = riscv_reg(m, dst);
	s = riscv_reg(m, a);

	/* The low half alone, with no Zba instruction. */
	riscv_zext(m, d, s);
}

/*
 * Copies a's low 32 bits sign-extended to 64 (sext.w, addiw with 0).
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
	d = riscv_reg(m, dst);
	s = riscv_reg(m, a);

	/* sext.w dst, a. */
	riscv_i(m, RV_OP_IMM_32, RV_F3_ADD, d, s, 0);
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
	riscv_overflow(m, 0, dst, a, b, label);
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
	riscv_overflow(m, RV_F7_SUB, dst, a, b, label);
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
	int fits;

	/* The physical registers. */
	d = riscv_reg(m, dst);
	s = riscv_reg(m, a);

	/* sext.w t6, a: the operand as the int32 it is. */
	riscv_i(m, RV_OP_IMM_32, RV_F3_ADD, RV_T6, s, 0);

	/* The sum in 64 bits, which holds every int32 sum, and the sum of 32 bits. */
	fits = riscv_fits12(value);
	if (fits) {
		riscv_i(m, RV_OP_IMM, RV_F3_ADD, RV_A5, RV_T6, value);
		riscv_i(m, RV_OP_IMM_32, RV_F3_ADD, d, RV_T6, value);
	} else {
		riscv_li(m, RV_A4, (int64_t)value);
		riscv_r(m, RV_OP_REG, RV_F3_ADD, 0, RV_A5, RV_T6, RV_A4);
		riscv_r(m, RV_OP_REG_32, RV_F3_ADD, 0, d, RV_T6, RV_A4);
	}

	/* They differ when the 32-bit one overflowed. */
	riscv_branch_to(m, RV_F3_BNE, d, RV_A5, label);
	riscv_zext(m, d, d);
}

/*
 * Gives the remainder of T0 by T1 in T0 (remw); T2 is not touched, though
 * the masm lets this lose it.  The result is not negative, so remw's sign
 * extension leaves the high half 0.
 */
void
vm_masm_srem32(
	struct vm_masm *m)
{
	riscv_r(m, RV_OP_REG_32, RV_F3_REM, RV_F7_MULDIV, RV_T0, RV_T0, RV_T1);
}

/*
 * Divides T0 by T1 and gives the quotient or the remainder in T0 (div, divu,
 * rem and remu, or their W forms); T2 is not touched.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (M Extension: DIV 4, DIVU 5, REM 6, REMU 7 in funct3 with funct7 1;
 * the W forms, the unsigned ones too, sign-extend their 32-bit result).
 */
void
vm_masm_divide(
	struct vm_masm *m,
	enum vm_masm_division kind,
	int wide)
{
	unsigned funct3;

	/* A kind that is not one. */
	if ((unsigned)kind >= (unsigned)VM_MASM_DIVISION_COUNT) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The kind's funct3. */
	funct3 = riscv_divisions[kind];

	/* 64 bits: one instruction. */
	if (wide != 0) {
		riscv_r(m, RV_OP_REG, funct3, RV_F7_MULDIV, RV_T0, RV_T0, RV_T1);
		return;
	}

	/* 32 bits: the W form, then the high half cleared. */
	riscv_r(m, RV_OP_REG_32, funct3, RV_F7_MULDIV, RV_T0, RV_T0, RV_T1);
	riscv_zext(m, RV_T0, RV_T0);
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
	s = riscv_reg(m, a);
	t = riscv_reg(m, b);

	/* b<cond> a, b, label. */
	riscv_compare(m, cond, s, t, label);
}

/*
 * Compares a's low 32 bits with b's and branches to label when cond holds.
 * Both are sign-extended first, which keeps the signed order and the
 * unsigned one.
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
	s = riscv_reg(m, a);
	t = riscv_reg(m, b);

	/* sext.w t6, a; sext.w a4, b; b<cond> t6, a4, label. */
	riscv_i(m, RV_OP_IMM_32, RV_F3_ADD, RV_T6, s, 0);
	riscv_i(m, RV_OP_IMM_32, RV_F3_ADD, RV_A4, t, 0);
	riscv_compare(m, cond, RV_T6, RV_A4, label);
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
	unsigned t;

	/* The physical register. */
	s = riscv_reg(m, a);

	/* Zero is in the zero register; any other value is built in a4. */
	t = RV_ZERO;
	if (value != 0) {
		t = RV_A4;
		riscv_li(m, t, (int64_t)value);
	}

	/* b<cond> a, t, label. */
	riscv_compare(m, cond, s, t, label);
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
	unsigned t;

	/* The physical register. */
	s = riscv_reg(m, a);

	/* sext.w t6, a: the operand as the int32 it is, against the constant sign-extended too. */
	riscv_i(m, RV_OP_IMM_32, RV_F3_ADD, RV_T6, s, 0);
	t = RV_ZERO;
	if (value != 0) {
		t = RV_A4;
		riscv_li(m, t, (int64_t)value);
	}

	/* b<cond> t6, t, label. */
	riscv_compare(m, cond, RV_T6, t, label);
}

/*
 * Jumps to label (jal zero).
 */
void
vm_masm_jump(
	struct vm_masm *m,
	vm_masm_label label)
{
	riscv_jump_to(m, label);
}

/*
 * Copies a register's 64 bits to a double register (fmv.d.x).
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
	d = riscv_freg(m, dst);
	s = riscv_reg(m, src);

	/* fmv.d.x dst, src. */
	riscv_r(m, RV_OP_FP, 0, RV_F7_FMV_D, d, s, 0);
}

/*
 * Copies a double register's 64 bits to a register (fmv.x.d).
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
	d = riscv_reg(m, dst);
	s = riscv_freg(m, src);

	/* fmv.x.d dst, src. */
	riscv_r(m, RV_OP_FP, 0, RV_F7_FMV_X, d, s, 0);
}

/*
 * Adds two doubles (fadd.d).
 */
void
vm_masm_fadd(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	riscv_farith(m, RV_F7_FADD, dst, a, b);
}

/*
 * Subtracts the double b from a (fsub.d).
 */
void
vm_masm_fsub(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	riscv_farith(m, RV_F7_FSUB, dst, a, b);
}

/*
 * Multiplies two doubles (fmul.d).
 */
void
vm_masm_fmul(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	riscv_farith(m, RV_F7_FMUL, dst, a, b);
}

/*
 * Divides the double a by b (fdiv.d).
 */
void
vm_masm_fdiv(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	riscv_farith(m, RV_F7_FDIV, dst, a, b);
}

/*
 * Turns a double's sign bit over (fneg.d, fsgnjn.d of the value with
 * itself), a NaN's too.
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
	d = riscv_freg(m, dst);
	s = riscv_freg(m, a);

	/* fneg.d dst, a. */
	riscv_r(m, RV_OP_FP, RV_F3_FSGNJN, RV_F7_FSGNJ, d, s, s);
}

/*
 * Makes the double of the int32 in a register's low 32 bits (fcvt.d.w,
 * which is exact: the rounding mode field is 0).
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
	d = riscv_freg(m, dst);
	s = riscv_reg(m, src);

	/* fcvt.d.w dst, src. */
	riscv_r(m, RV_OP_FP, RV_RM_NEAREST, RV_F7_FCVT_D, d, s, 0);
}

/*
 * Makes the int32 of a double's whole part in a register's low 32 bits
 * (fcvt.w.d rounding towards zero).  A NaN, and one out of range, give the
 * nearest int32 (a NaN the greatest), with no trap.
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
	d = riscv_reg(m, dst);
	s = riscv_freg(m, src);

	/* fcvt.w.d dst, src, rtz. */
	riscv_r(m, RV_OP_FP, RV_RM_ZERO, RV_F7_FCVT_W, d, s, 0);
}

/*
 * Makes the double of a single (fcvt.d.s, which is exact: the rounding mode
 * field is 0).  The single is NaN-boxed, as every single of this machine is.
 */
void
vm_masm_fpromote(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = riscv_freg(m, dst);
	s = riscv_freg(m, a);

	/* fcvt.d.s dst, a. */
	riscv_r(m, RV_OP_FP, RV_RM_NEAREST, RV_F7_FCVT_D_S, d, s, RV_FMT_S);
}

/*
 * Makes the single of a double (fcvt.s.d), NaN-boxed.
 */
void
vm_masm_fdemote(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = riscv_freg(m, dst);
	s = riscv_freg(m, a);

	/* fcvt.s.d dst, a. */
	riscv_r(m, RV_OP_FP, RV_RM_DYNAMIC, RV_F7_FCVT_S_D, d, s, RV_FMT_D);
}

/*
 * Makes the double of a register's int64 (fcvt.d.l).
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
	d = riscv_freg(m, dst);
	s = riscv_reg(m, src);

	/* fcvt.d.l dst, src. */
	riscv_r(m, RV_OP_FP, RV_RM_DYNAMIC, RV_F7_FCVT_D, d, s, RV_INT_L);
}

/*
 * Makes the single of a register's int64 (fcvt.s.l), NaN-boxed.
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
	d = riscv_freg(m, dst);
	s = riscv_reg(m, src);

	/* fcvt.s.l dst, src. */
	riscv_r(m, RV_OP_FP, RV_RM_DYNAMIC, RV_F7_FCVT_S, d, s, RV_INT_L);
}

/*
 * Makes the int64 of a double's whole part (fcvt.l.d rounding towards zero).
 * A NaN, and one out of range, give the nearest int64 (a NaN the greatest),
 * with no trap.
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
	d = riscv_reg(m, dst);
	s = riscv_freg(m, src);

	/* fcvt.l.d dst, src, rtz. */
	riscv_r(m, RV_OP_FP, RV_RM_ZERO, RV_F7_FCVT_W, d, s, RV_INT_L);
}

/*
 * Loads a double from the constant table (fld).
 */
void
vm_masm_fload_const(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	uint32_t index)
{
	unsigned d;
	unsigned consts;

	/* The physical registers. */
	d = riscv_freg(m, dst);
	consts = riscv_registers[VM_MASM_CONSTS];

	/* An entry whose offset the table cannot have. */
	if (index > INT32_MAX / 8) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* fld dst, 8 * index(consts). */
	riscv_load(m, RV_OP_LOAD_FP, RV_F3_D, d, consts, (int32_t)(index * 8U));
}

/*
 * Compares two doubles and branches to label when cond holds.  The
 * comparisons give 0 for a NaN, which FNE and FUNORD turn into the branch.
 */
void
vm_masm_fbranch(
	struct vm_masm *m,
	enum vm_masm_fcond cond,
	enum vm_masm_freg a,
	enum vm_masm_freg b,
	vm_masm_label label)
{
	riscv_fbranch(m, RV_F7_FCMP, cond, a, b, label);
}

/*
 * Loads a double from memory (fld).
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
	d = riscv_freg(m, dst);
	b = riscv_reg(m, base);

	/* fld dst, disp(base). */
	riscv_load(m, RV_OP_LOAD_FP, RV_F3_D, d, b, disp);
}

/*
 * Stores a double to memory (fsd).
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
	unsigned address;
	int32_t offset;
	int aligned;

	/* The physical registers. */
	s = riscv_freg(m, src);
	b = riscv_reg(m, base);

	/* An access the width does not divide is refused. */
	aligned = riscv_aligned(m, RV_F3_D, disp);
	if (!aligned)
		return;

	/* fsd src, disp(base). */
	address = riscv_address(m, b, disp, &offset);
	riscv_s(m, RV_OP_STORE_FP, RV_F3_D, s, address, offset);
}

/*
 * Takes the square root of a double (fsqrt.d).
 */
void
vm_masm_fsqrt(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	riscv_fsqrt(m, RV_F7_FSQRT_D, dst, a);
}

/*
 * Loads a single from memory (flw, which fills the high half of the register
 * with ones, the box that marks a single).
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
	d = riscv_freg(m, dst);
	b = riscv_reg(m, base);

	/* flw dst, disp(base). */
	riscv_load(m, RV_OP_LOAD_FP, RV_F3_W, d, b, disp);
}

/*
 * Copies a single's 32 bits to a register, whose high half becomes 0
 * (fmv.x.w, which extends the sign, then the high half is cleared).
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
	d = riscv_reg(m, dst);
	s = riscv_freg(m, src);

	/* fmv.x.w dst, src. */
	riscv_r(m, RV_OP_FP, 0, RV_F7_FMV_X_W, d, s, 0);

	/* The high half cleared. */
	riscv_zext(m, d, d);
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

	/* f<op>.s dst, a, b. */
	riscv_farith(m, riscv_single_funct7[op], dst, a, b);
}

/*
 * Takes the square root of a single (fsqrt.s).
 */
void
vm_masm_fsqrt32(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	riscv_fsqrt(m, RV_F7_FSQRT_S, dst, a);
}

/*
 * Compares two singles and branches to label when cond holds, as fbranch does
 * two doubles.
 */
void
vm_masm_fbranch32(
	struct vm_masm *m,
	enum vm_masm_fcond cond,
	enum vm_masm_freg a,
	enum vm_masm_freg b,
	vm_masm_label label)
{
	riscv_fbranch(m, RV_F7_FCMP_S, cond, a, b, label);
}

/*
 * Calls the C function at address, number callee, with the arguments in a0 to
 * a3: jal to the function's entry of the relay, which the linking fills in.
 */
void
vm_masm_call(
	struct vm_masm *m,
	uint32_t callee,
	uint64_t address,
	uint32_t count,
	const struct vm_masm_arg *args)
{
	uint32_t at;
	int error;

	/* Too many arguments, none where some are said to be, or no function. */
	if (count > VM_MASM_ARGS_MAX || address == 0U || (count > 0U && args == NULL)) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The arguments into their registers. */
	error = riscv_call_args(m, count, args);
	if (error != 0)
		return;

	/* jal ra, relay entry: the offset is left for the linking. */
	at = (uint32_t)vm_masm_offset(m);
	vm_masm_put32(m, riscv_jump_word(RV_RA, 0));
	vm_masm_put_site(m, at, callee, address);
}

/*
 * Goes on in another unit's code: REGS from scratch slot 0, CONSTS from slot
 * 1, then a jump to the address in RET (jalr zero, 0(a0)).
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (RV64I LD; JALR).
 */
void
vm_masm_enter_unit(
	struct vm_masm *m)
{
	unsigned registers;
	unsigned consts;
	unsigned target;

	/* The other unit's frame and table, then its code. */
	registers = riscv_reg(m, VM_MASM_REGS);
	consts = riscv_reg(m, VM_MASM_CONSTS);
	target = riscv_reg(m, VM_MASM_RET);
	riscv_load(m, RV_OP_LOAD, RV_F3_D, registers, RV_SP, (int32_t)VM_MASM_SCRATCH_AT(0U));
	riscv_load(m, RV_OP_LOAD, RV_F3_D, consts, RV_SP, (int32_t)VM_MASM_SCRATCH_AT(1U));
	riscv_i(m, RV_OP_JALR, 0, RV_ZERO, target, 0);
}

/* Gives how far an auipc and jalr pair reaches. */
uint64_t
vm_masm_call_reach(void)
{
	return UINT64_C(0x80000000);
}

/* Gives the bytes of a relay for count functions. */
size_t
vm_masm_relay_size(
	uint32_t count,
	int use_far)
{
	if (use_far != 0)
		return (size_t)count * RV_RELAY_FAR;
	return (size_t)count * RV_RELAY_NEAR;
}

/* Gives how far from the relay's start a call may be: what a jal reaches. */
uint32_t
vm_masm_relay_reach(void)
{
	return (uint32_t)RV_JUMP_MAX + 2U;
}

/*
 * Tells whether a relay anywhere in [low, high) is to use its far form: when
 * the range is not given, or a function is out of an auipc and jalr pair's
 * reach from some place of it.
 */
int
vm_masm_relay_far(
	const uint64_t *addresses,
	uint32_t count,
	uint64_t low,
	uint64_t high)
{
	uint32_t i;
	int reaches_low;
	int reaches_high;

	/* No range: nothing is known to be near. */
	if (high < low || high - low < RV_RELAY_NEAR)
		return 1;

	/* Every function there is, from the farthest places of an entry. */
	for (i = 0; i < count; i++) {
		if (addresses[i] == 0U)
			continue;
		reaches_low = riscv_pair_reaches(low, addresses[i]);
		reaches_high = riscv_pair_reaches(high - RV_RELAY_NEAR, addresses[i]);
		if (!reaches_low || !reaches_high)
			return 1;
	}

	/* All of them are near. */
	return 0;
}

/*
 * Writes the relay that runs at place into bytes: an entry each, in order of
 * the functions' numbers, that goes to the function (one with no function
 * traps).  0, or an error.
 */
int
vm_masm_relay(
	unsigned char *bytes,
	uint64_t place,
	const uint64_t *addresses,
	uint32_t count,
	int use_far)
{
	struct vm_masm m;
	size_t size;
	uint32_t i;
	int error;

	/* The entries in a buffer of their size. */
	size = vm_masm_relay_size(count, use_far);
	vm_masm_init(&m, size);
	for (i = 0; i < count; i++)
		riscv_relay_entry(&m, place + vm_masm_offset(&m), addresses[i], use_far);

	/* Into the caller's bytes when they were all written. */
	error = m.error;
	if (error == 0 && (m.size != size || size == 0U))
		error = EINVAL;
	if (error == 0)
		memcpy(bytes, m.bytes, size);
	vm_masm_release(&m);
	return error;
}

/*
 * Writes the offset of every jal into the code's copy at bytes, which runs at
 * place, to the callee's entry of the relay: EINVAL for no relay or one a jal
 * does not reach.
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
	uint64_t target;
	uint64_t entry;
	int64_t distance;
	uint32_t word;
	uint32_t at;
	uint32_t i;

	/* The size of one entry of the relay. */
	entry = vm_masm_relay_size(1U, use_far);
	if (count != 0U && relay == 0U)
		return EINVAL;

	/* Each call: the offset counts from the jal itself. */
	for (i = 0; i < count; i++) {
		at = sites[i].at;
		word = (uint32_t)bytes[at] | ((uint32_t)bytes[at + 1U] << 8) | ((uint32_t)bytes[at + 2U] << 16) |
		    ((uint32_t)bytes[at + 3U] << 24);
		if (word != 0x000000efU)
			return EINVAL;
		target = relay + (uint64_t)sites[i].callee * entry;
		distance = (int64_t)(target - (place + at));

		/* A jal reaches 1 MiB each way, in steps of 2. */
		if (distance < RV_JUMP_MIN || distance > RV_JUMP_MAX || distance % 2 != 0)
			return EINVAL;
		word = riscv_jump_word(RV_RA, (int32_t)distance);
		bytes[at] = (unsigned char)(word & 0xffU);
		bytes[at + 1U] = (unsigned char)((word >> 8) & 0xffU);
		bytes[at + 2U] = (unsigned char)((word >> 16) & 0xffU);
		bytes[at + 3U] = (unsigned char)((word >> 24) & 0xffU);
	}

	/* Succeeded. */
	return 0;
}

/*
 * Tells whether an auipc at from and the jalr after it reach to: an offset in
 * [-2^31 - 2^11, 2^31 - 2^11).
 */
static int
riscv_pair_reaches(
	uint64_t from,
	uint64_t to)
{
	if (to >= from)
		return to - from < UINT64_C(0x7ffff800);
	return from - to <= UINT64_C(0x80000800);
}

/*
 * Writes one entry of a relay, which runs at place and goes to address.
 *
 * The near form is auipc t6 and jalr zero, lo(t6); the far one builds the
 * address in t6 and jumps with jalr zero, 0(t6), padded to its size.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (AUIPC, U-type with opcode 0010111; JALR; EBREAK 0x00100073; NOP,
 * addi x0, x0, 0).
 */
static void
riscv_relay_entry(
	struct vm_masm *m,
	uint64_t place,
	uint64_t address,
	int use_far)
{
	size_t start;
	uint64_t offset;
	uint32_t high;
	int32_t low;
	int reaches;

	/* The entry's end, whatever it is made of. */
	start = vm_masm_offset(m);

	/* No function: traps. */
	if (address == 0U) {
		while (vm_masm_offset(m) - start < vm_masm_relay_size(1U, use_far) && m->error == 0)
			vm_masm_put32(m, RV_EBREAK);
		return;
	}

	/* The far form. */
	if (use_far != 0) {
		riscv_li(m, RV_T6, (int64_t)address);
		riscv_i(m, RV_OP_JALR, 0, RV_ZERO, RV_T6, 0);
		while (vm_masm_offset(m) - start < RV_RELAY_FAR && m->error == 0)
			vm_masm_put32(m, RV_NOP);
		return;
	}

	/* The near form, which the caller has judged to reach. */
	reaches = riscv_pair_reaches(place, address);
	if (!reaches) {
		vm_masm_fail(m, EINVAL);
		return;
	}
	offset = address - place;
	low = riscv_low12((int64_t)offset);
	high = (uint32_t)((offset - (uint64_t)(int64_t)low) >> 12) & 0xfffffU;
	vm_masm_put32(m, RV_OP_AUIPC | ((uint32_t)RV_T6 << 7) | (high << 12));
	riscv_i(m, RV_OP_JALR, 0, RV_ZERO, RV_T6, low);
}

/* Gives a virtual register's physical one (EINVAL, and zero, for one that is none). */
static unsigned
riscv_reg(
	struct vm_masm *m,
	enum vm_masm_reg reg)
{
	/* A register the masm does not have. */
	if ((unsigned)reg >= VM_MASM_REG_COUNT) {
		vm_masm_fail(m, EINVAL);
		return RV_ZERO;
	}

	/* Its physical register. */
	return riscv_registers[reg];
}

/* Gives a virtual double register's physical one (EINVAL, and f0, for one that is none). */
static unsigned
riscv_freg(
	struct vm_masm *m,
	enum vm_masm_freg reg)
{
	/* A register the masm does not have. */
	if ((unsigned)reg >= VM_MASM_FREG_COUNT) {
		vm_masm_fail(m, EINVAL);
		return 0;
	}

	/* F0 to F3 are f0 to f3. */
	return (unsigned)reg;
}

/*
 * Writes an R-type instruction.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (Base Instruction Formats, R-type).
 */
static void
riscv_r(
	struct vm_masm *m,
	unsigned opcode,
	unsigned funct3,
	unsigned funct7,
	unsigned rd,
	unsigned rs1,
	unsigned rs2)
{
	uint32_t word;

	/* funct7 | rs2 | rs1 | funct3 | rd | opcode. */
	word = opcode |
	    ((uint32_t)rd << 7) |
	    ((uint32_t)funct3 << 12) |
	    ((uint32_t)rs1 << 15) |
	    ((uint32_t)rs2 << 20) |
	    ((uint32_t)funct7 << 25);
	vm_masm_put32(m, word);
}

/*
 * Writes an I-type instruction, with the low 12 bits of imm.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (Base Instruction Formats, I-type).
 */
static void
riscv_i(
	struct vm_masm *m,
	unsigned opcode,
	unsigned funct3,
	unsigned rd,
	unsigned rs1,
	int32_t imm)
{
	uint32_t word;

	/* imm[11:0] | rs1 | funct3 | rd | opcode. */
	word = opcode |
	    ((uint32_t)rd << 7) |
	    ((uint32_t)funct3 << 12) |
	    ((uint32_t)rs1 << 15) |
	    (((uint32_t)imm & 0xfffU) << 20);
	vm_masm_put32(m, word);
}

/*
 * Writes an S-type instruction, with the low 12 bits of imm.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (Base Instruction Formats, S-type).
 */
static void
riscv_s(
	struct vm_masm *m,
	unsigned opcode,
	unsigned funct3,
	unsigned rs2,
	unsigned rs1,
	int32_t imm)
{
	uint32_t word;

	/* imm[11:5] | rs2 | rs1 | funct3 | imm[4:0] | opcode. */
	word = opcode |
	    (((uint32_t)imm & 0x1fU) << 7) |
	    ((uint32_t)funct3 << 12) |
	    ((uint32_t)rs1 << 15) |
	    ((uint32_t)rs2 << 20) |
	    ((((uint32_t)imm >> 5) & 0x7fU) << 25);
	vm_masm_put32(m, word);
}

/*
 * Gives a B-type branch with an even offset.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (Immediate Encoding Variants, B-type: imm[12|10:5] in bits 31:25,
 * imm[4:1|11] in bits 11:7).
 */
static uint32_t
riscv_branch_word(
	unsigned funct3,
	unsigned rs1,
	unsigned rs2,
	int32_t offset)
{
	uint32_t imm;
	uint32_t word;

	/* The fields, with the immediate's bits put where B-type has them. */
	imm = (uint32_t)offset;
	word = RV_OP_BRANCH |
	    ((uint32_t)funct3 << 12) |
	    ((uint32_t)rs1 << 15) |
	    ((uint32_t)rs2 << 20) |
	    (((imm >> 11) & 0x1U) << 7) |
	    (((imm >> 1) & 0xfU) << 8) |
	    (((imm >> 5) & 0x3fU) << 25) |
	    (((imm >> 12) & 0x1U) << 31);
	return word;
}

/*
 * Gives a J-type jump with an even offset.
 * Values referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (Immediate Encoding Variants, J-type: imm[20|10:1|11|19:12] in
 * bits 31:12).
 */
static uint32_t
riscv_jump_word(
	unsigned rd,
	int32_t offset)
{
	uint32_t imm;
	uint32_t word;

	/* The fields, with the immediate's bits put where J-type has them. */
	imm = (uint32_t)offset;
	word = RV_OP_JAL |
	    ((uint32_t)rd << 7) |
	    (((imm >> 12) & 0xffU) << 12) |
	    (((imm >> 11) & 0x1U) << 20) |
	    (((imm >> 1) & 0x3ffU) << 21) |
	    (((imm >> 20) & 0x1U) << 31);
	return word;
}

/* Tells whether a value is a 12-bit immediate (-2048 to 2047). */
static int
riscv_fits12(
	int64_t value)
{
	if (value >= -2048 && value <= 2047)
		return 1;
	return 0;
}

/* Gives the low 12 bits of a value, sign-extended. */
static int32_t
riscv_low12(
	int64_t value)
{
	int32_t low;

	/* The bits, and the sign of bit 11. */
	low = (int32_t)((uint64_t)value & 0xfffU);
	if (low >= 0x800)
		low -= 0x1000;
	return low;
}

/*
 * Writes the instructions that set rd to a 64-bit value: at most 8 of
 * lui, addiw, slli and addi.
 * Procedure referenced: The RISC-V Instruction Set Manual, Volume I, version
 * 20240411 (LUI and ADDIW: lui sets bits 31:12 and sign-extends, addiw adds
 * in 32 bits and sign-extends).
 */
static void
riscv_li(
	struct vm_masm *m,
	unsigned rd,
	int64_t value)
{
	uint64_t rest;
	uint32_t high;
	int32_t low;
	unsigned shift;

	/* The low 12 bits, and what is above them once they are taken away. */
	low = riscv_low12(value);
	rest = (uint64_t)value - (uint64_t)(int64_t)low;

	/* A value of 32 bits: lui for bits 31:12, addiw (which wraps in 32 bits) or addi for the rest. */
	if (value >= INT32_MIN && value <= INT32_MAX) {
		high = (uint32_t)(rest >> 12) & 0xfffffU;
		if (high == 0U) {
			riscv_i(m, RV_OP_IMM, RV_F3_ADD, rd, RV_ZERO, low);
			return;
		}
		vm_masm_put32(m, RV_OP_LUI | ((uint32_t)rd << 7) | (high << 12));
		if (low != 0)
			riscv_i(m, RV_OP_IMM_32, RV_F3_ADD, rd, rd, low);
		return;
	}

	/* A larger one: the part above, shifted down past its low zeros (with its sign), built first. */
	shift = 12;
	rest = (rest >> 12) | ((rest >> 63) * ~(~UINT64_C(0) >> 12));
	while ((rest & 1U) == 0U) {
		rest = (rest >> 1) | (rest & (UINT64_C(1) << 63));
		shift++;
	}
	riscv_li(m, rd, (int64_t)rest);

	/* slli rd, rd, shift; then addi rd, rd, low. */
	riscv_i(m, RV_OP_IMM, RV_F3_SLL, rd, rd, (int32_t)shift);
	if (low != 0)
		riscv_i(m, RV_OP_IMM, RV_F3_ADD, rd, rd, low);
}

/* Writes mv rd, rs (addi rd, rs, 0). */
static void
riscv_move(
	struct vm_masm *m,
	unsigned rd,
	unsigned rs)
{
	riscv_i(m, RV_OP_IMM, RV_F3_ADD, rd, rs, 0);
}

/*
 * Gives the register, and the 12-bit offset from it, that name base plus
 * disp: base itself where disp fits, else t6 set to base plus the rest.
 */
static unsigned
riscv_address(
	struct vm_masm *m,
	unsigned base,
	int32_t disp,
	int32_t *offset)
{
	int64_t high;
	int32_t low;
	int fits;

	/* A disp the instruction takes itself. */
	fits = riscv_fits12(disp);
	if (fits) {
		*offset = disp;
		return base;
	}

	/* The rest above the low 12 bits, in units of 4 KiB. */
	low = riscv_low12(disp);
	high = ((int64_t)disp - low) / 4096;

	/*
	 * lui t6, high where it is lui's signed 20 bits.  Near the greatest
	 * int32 it is not (lui would give a negative address): the whole disp is
	 * built instead.
	 */
	if (high <= 0x7ffff) {
		vm_masm_put32(m, RV_OP_LUI | ((uint32_t)RV_T6 << 7) | (((uint32_t)high & 0xfffffU) << 12));
		*offset = low;
	} else {
		riscv_li(m, RV_T6, (int64_t)disp);
		*offset = 0;
	}

	/* add t6, t6, base. */
	riscv_r(m, RV_OP_REG, RV_F3_ADD, 0, RV_T6, RV_T6, base);
	return RV_T6;
}

/*
 * Tells whether disp is a multiple of the width of an access (funct3's low
 * two bits are its log2), and fails the assembler with EINVAL when it is not:
 * a misaligned access traps on a machine that does not do it in hardware,
 * where the firmware's emulation takes hundreds of times as long.
 */
static int
riscv_aligned(
	struct vm_masm *m,
	unsigned funct3,
	int32_t disp)
{
	uint32_t size;

	/* The bytes of the access: 1, 2, 4 or 8. */
	size = 1U << (funct3 & 3U);

	/* The low bits of a negative disp's two's complement tell as much as a positive one's. */
	if (((uint32_t)disp & (size - 1U)) != 0U) {
		vm_masm_fail(m, EINVAL);
		return 0;
	}

	/* Succeeded: the access is aligned where base is. */
	return 1;
}

/* Writes a load of the given width (opcode and funct3) from base plus disp. */
static void
riscv_load(
	struct vm_masm *m,
	unsigned opcode,
	unsigned funct3,
	unsigned rd,
	unsigned base,
	int32_t disp)
{
	unsigned address;
	int32_t offset;
	int aligned;

	/* An access the width does not divide is refused. */
	aligned = riscv_aligned(m, funct3, disp);
	if (!aligned)
		return;

	/* The address, then the load. */
	address = riscv_address(m, base, disp, &offset);
	riscv_i(m, opcode, funct3, rd, address, offset);
}

/* Writes a store of the given width (funct3) of rs at base plus disp. */
static void
riscv_store(
	struct vm_masm *m,
	unsigned funct3,
	unsigned rs,
	unsigned base,
	int32_t disp)
{
	unsigned address;
	int32_t offset;
	int aligned;

	/* An access the width does not divide is refused. */
	aligned = riscv_aligned(m, funct3, disp);
	if (!aligned)
		return;

	/* The address, then the store. */
	address = riscv_address(m, base, disp, &offset);
	riscv_s(m, RV_OP_STORE, funct3, rs, address, offset);
}

/* Writes base plus index shifted left by shift into a4, and gives a4. */
static unsigned
riscv_index(
	struct vm_masm *m,
	unsigned base,
	unsigned index,
	unsigned shift)
{
	/* slli a4, index, shift; add a4, a4, base (or add a4, base, index with no shift). */
	if (shift == 0U) {
		riscv_r(m, RV_OP_REG, RV_F3_ADD, 0, RV_A4, base, index);
	} else {
		riscv_i(m, RV_OP_IMM, RV_F3_SLL, RV_A4, index, (int32_t)shift);
		riscv_r(m, RV_OP_REG, RV_F3_ADD, 0, RV_A4, RV_A4, base);
	}
	return RV_A4;
}

/* Writes a 64-bit operation of two registers. */
static void
riscv_op(
	struct vm_masm *m,
	unsigned funct3,
	unsigned funct7,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	unsigned d;
	unsigned s;
	unsigned t;

	/* The physical registers. */
	d = riscv_reg(m, dst);
	s = riscv_reg(m, a);
	t = riscv_reg(m, b);

	/* op dst, a, b. */
	riscv_r(m, RV_OP_REG, funct3, funct7, d, s, t);
}

/* Writes a 64-bit operation of a register and a sign-extended constant, through t6 where it does not fit. */
static void
riscv_op_imm(
	struct vm_masm *m,
	unsigned funct3,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	unsigned d;
	unsigned s;
	int fits;

	/* The physical registers. */
	d = riscv_reg(m, dst);
	s = riscv_reg(m, a);

	/* opi dst, a, value; or li t6, value and op dst, a, t6. */
	fits = riscv_fits12(value);
	if (fits) {
		riscv_i(m, RV_OP_IMM, funct3, d, s, value);
	} else {
		riscv_li(m, RV_T6, (int64_t)value);
		riscv_r(m, RV_OP_REG, funct3, 0, d, s, RV_T6);
	}
}

/* Writes a shift by a constant count of 0 to 63; kind is the immediate's high bits (srai's). */
static void
riscv_shift_imm(
	struct vm_masm *m,
	unsigned funct3,
	int32_t kind,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	unsigned count)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = riscv_reg(m, dst);
	s = riscv_reg(m, a);

	/* A count RV64 does not have. */
	if (count > 63U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* shift dst, a, count. */
	riscv_i(m, RV_OP_IMM, funct3, d, s, kind | (int32_t)count);
}

/* Writes rs's low 32 bits into rd with the high half cleared: slli by 32, then srli by 32. */
static void
riscv_zext(
	struct vm_masm *m,
	unsigned rd,
	unsigned rs)
{
	riscv_i(m, RV_OP_IMM, RV_F3_SLL, rd, rs, 32);
	riscv_i(m, RV_OP_IMM, RV_F3_SR, rd, rd, 32);
}

/*
 * Writes a rotation right of a by count's low 6 bits (RV_OP_REG) or of a's low
 * 32 bits by the low 5 (RV_OP_REG_32), without Zbb: the value shifted left by
 * the negated count (t6) or'ed with the value shifted right by the count (a4).
 * The registers that dst, a and count may name (riscv_registers[]) are none of
 * t6, a4 and a5, so they are read before dst is written.  A count of 0 shifts
 * neither way, and the or of the two is the value.
 */
static void
riscv_rotate(
	struct vm_masm *m,
	unsigned opcode,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	unsigned d;
	unsigned s;
	unsigned c;

	/* The physical registers. */
	d = riscv_reg(m, dst);
	s = riscv_reg(m, a);
	c = riscv_reg(m, count);

	/* sub t6, zero, count; sll t6, a, t6; srl a4, a, count; or dst, t6, a4. */
	riscv_r(m, RV_OP_REG, RV_F3_ADD, RV_F7_SUB, RV_T6, RV_ZERO, c);
	riscv_r(m, opcode, RV_F3_SLL, 0, RV_T6, s, RV_T6);
	riscv_r(m, opcode, RV_F3_SR, 0, RV_A4, s, c);
	riscv_r(m, RV_OP_REG, RV_F3_OR, 0, d, RV_T6, RV_A4);

	/* The 32-bit shifts sign-extend their results: the high half cleared. */
	if (opcode == RV_OP_REG_32)
		riscv_zext(m, d, d);
}

/* Writes a 32-bit operation of two registers, whose result's high half is cleared. */
static void
riscv_op32(
	struct vm_masm *m,
	unsigned opcode,
	unsigned funct3,
	unsigned funct7,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	unsigned d;
	unsigned s;
	unsigned t;

	/* The physical registers. */
	d = riscv_reg(m, dst);
	s = riscv_reg(m, a);
	t = riscv_reg(m, b);

	/* op dst, a, b; then the high half cleared. */
	riscv_r(m, opcode, funct3, funct7, d, s, t);
	riscv_zext(m, d, d);
}

/*
 * Writes a signed 32-bit add or subtraction (funct7 RV_F7_SUB) that
 * branches on overflow: the result in 64 bits of the sign-extended operands
 * against the 32-bit one.
 */
static void
riscv_overflow(
	struct vm_masm *m,
	unsigned funct7,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b,
	vm_masm_label label)
{
	unsigned d;
	unsigned s;
	unsigned t;

	/* The physical registers. */
	d = riscv_reg(m, dst);
	s = riscv_reg(m, a);
	t = riscv_reg(m, b);

	/* sext.w t6, a; sext.w a4, b: the operands as the int32s they are. */
	riscv_i(m, RV_OP_IMM_32, RV_F3_ADD, RV_T6, s, 0);
	riscv_i(m, RV_OP_IMM_32, RV_F3_ADD, RV_A4, t, 0);

	/* The exact result in a5, and the 32-bit one, sign-extended, in dst. */
	riscv_r(m, RV_OP_REG, RV_F3_ADD, funct7, RV_A5, RV_T6, RV_A4);
	riscv_r(m, RV_OP_REG_32, RV_F3_ADD, funct7, d, RV_T6, RV_A4);

	/* They differ when the 32-bit one overflowed. */
	riscv_branch_to(m, RV_F3_BNE, d, RV_A5, label);
	riscv_zext(m, d, d);
}

/* Writes jal zero, label, waiting for the label. */
static void
riscv_jump_to(
	struct vm_masm *m,
	vm_masm_label label)
{
	uint32_t word;

	/* The place waits, then the jump with no offset yet. */
	vm_masm_wait(m, label, (uint32_t)m->size, RV_FIXUP_JUMP);
	word = riscv_jump_word(RV_ZERO, 0);
	vm_masm_put32(m, word);
}

/* Tells whether a conditional branch to label must be the long form. */
static int
riscv_is_far(
	const struct vm_masm *m,
	vm_masm_label label)
{
	uint32_t target;

	/* A label the assembler did not make is refused where it waits. */
	if (label >= m->label_count)
		return 0;

	/* One bound already is behind: its distance is known. */
	target = m->labels[label];
	if (target != RV_UNBOUND) {
		if ((int64_t)target - (int64_t)m->size < RV_BRANCH_MIN)
			return 1;
		return 0;
	}

	/* One ahead is far when it was marked so. */
	if (label < m->far_labels)
		return 1;
	return 0;
}

/*
 * Writes a conditional branch to label: the branch itself, or the inverted
 * one over a jump where the label may be out of a branch's reach (the
 * inverted funct3 is the other one of the pair: bit 0).
 */
static void
riscv_branch_to(
	struct vm_masm *m,
	unsigned funct3,
	unsigned rs1,
	unsigned rs2,
	vm_masm_label label)
{
	uint32_t word;
	int use_far;

	/* The long form: b<inverse> +8; jal zero, label. */
	use_far = riscv_is_far(m, label);
	if (use_far) {
		word = riscv_branch_word(funct3 ^ 1U, rs1, rs2, 8);
		vm_masm_put32(m, word);
		riscv_jump_to(m, label);
		return;
	}

	/* The short form, waiting for the label. */
	vm_masm_wait(m, label, (uint32_t)m->size, RV_FIXUP_BRANCH);
	word = riscv_branch_word(funct3, rs1, rs2, 0);
	vm_masm_put32(m, word);
}

/* Writes the branch of a condition on two registers. */
static void
riscv_compare(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	unsigned rs1,
	unsigned rs2,
	vm_masm_label label)
{
	/* A condition the masm does not have. */
	if ((unsigned)cond >= VM_MASM_COND_COUNT) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The operands in the branch's order. */
	if (riscv_condition_swapped[cond] != 0U) {
		riscv_branch_to(m, riscv_condition_funct3[cond], rs2, rs1, label);
	} else {
		riscv_branch_to(m, riscv_condition_funct3[cond], rs1, rs2, label);
	}
}

/* Writes a double operation of two registers, rounded in the dynamic mode. */
static void
riscv_farith(
	struct vm_masm *m,
	unsigned funct7,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	unsigned d;
	unsigned s;
	unsigned t;

	/* The physical registers. */
	d = riscv_freg(m, dst);
	s = riscv_freg(m, a);
	t = riscv_freg(m, b);

	/* f<op>.d dst, a, b. */
	riscv_r(m, RV_OP_FP, RV_RM_DYNAMIC, funct7, d, s, t);
}

/*
 * Writes a comparison of two double registers by funct7 (of doubles or of
 * singles) into t6 and the branch of cond.
 */
static void
riscv_fbranch(
	struct vm_masm *m,
	unsigned funct7,
	enum vm_masm_fcond cond,
	enum vm_masm_freg a,
	enum vm_masm_freg b,
	vm_masm_label label)
{
	unsigned s;
	unsigned t;
	unsigned branch;

	/* The physical registers. */
	s = riscv_freg(m, a);
	t = riscv_freg(m, b);

	/* The comparison into t6, and whether the branch is on its being 1. */
	branch = RV_F3_BNE;
	switch (cond) {
	case VM_MASM_FEQ:
		riscv_r(m, RV_OP_FP, RV_F3_FEQ, funct7, RV_T6, s, t);
		break;
	case VM_MASM_FNE:
		riscv_r(m, RV_OP_FP, RV_F3_FEQ, funct7, RV_T6, s, t);
		branch = RV_F3_BEQ;
		break;
	case VM_MASM_FLT:
		riscv_r(m, RV_OP_FP, RV_F3_FLT, funct7, RV_T6, s, t);
		break;
	case VM_MASM_FLE:
		riscv_r(m, RV_OP_FP, RV_F3_FLE, funct7, RV_T6, s, t);
		break;
	case VM_MASM_FGT:
		riscv_r(m, RV_OP_FP, RV_F3_FLT, funct7, RV_T6, t, s);
		break;
	case VM_MASM_FGE:
		riscv_r(m, RV_OP_FP, RV_F3_FLE, funct7, RV_T6, t, s);
		break;
	case VM_MASM_FUNORD:
		/* A value equals itself unless it is a NaN. */
		riscv_r(m, RV_OP_FP, RV_F3_FEQ, funct7, RV_T6, s, s);
		riscv_r(m, RV_OP_FP, RV_F3_FEQ, funct7, RV_A4, t, t);
		riscv_r(m, RV_OP_REG, RV_F3_AND, 0, RV_T6, RV_T6, RV_A4);
		branch = RV_F3_BEQ;
		break;
	default:
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* bnez or beqz t6, label. */
	riscv_branch_to(m, branch, RV_T6, RV_ZERO, label);
}

/* Writes the square root of a double or a single (by funct7), rounded in the dynamic mode. */
static void
riscv_fsqrt(
	struct vm_masm *m,
	unsigned funct7,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = riscv_freg(m, dst);
	s = riscv_freg(m, a);

	/* fsqrt dst, a: the second source field is 0. */
	riscv_r(m, RV_OP_FP, RV_RM_DYNAMIC, funct7, d, s, 0);
}

/*
 * Moves a call's arguments into a0 to a3: 0, or EINVAL.
 *
 * The registers' values move first, from the last argument down: a source
 * is never an argument register but RET (a0), which the first argument's
 * move, made last, overwrites; so no move loses what another still reads.
 */
static int
riscv_call_args(
	struct vm_masm *m,
	uint32_t count,
	const struct vm_masm_arg *args)
{
	const struct vm_masm_arg *arg;
	uint32_t i;
	unsigned source;
	int taken;

	/* Every argument's kind and slot, before anything is written. */
	for (i = 0; i < count; i++) {
		arg = &args[i];
		if ((unsigned)arg->kind > VM_MASM_ARG_LOCAL) {
			vm_masm_fail(m, EINVAL);
			return EINVAL;
		}
		if (arg->kind == VM_MASM_ARG_SCRATCH &&
		    (arg->value < 0 || arg->value >= (int64_t)VM_MASM_SCRATCH_SLOTS)) {
			vm_masm_fail(m, EINVAL);
			return EINVAL;
		}
		if (arg->kind == VM_MASM_ARG_LOCAL) {
			/* A slot the unit has not taken. */
			taken = vm_masm_local_taken(m, arg->value);
			if (!taken)
				return EINVAL;
		}
	}

	/* The registers' values: mv a<i>, source. */
	for (i = count; i > 0U; i--) {
		arg = &args[i - 1U];
		if (arg->kind != VM_MASM_ARG_REG)
			continue;
		source = riscv_reg(m, arg->reg);
		if (source != RV_A0 + i - 1U)
			riscv_move(m, RV_A0 + i - 1U, source);
	}

	/* The constants (li a<i>) and the slots' addresses (addi a<i>, sp, offset). */
	for (i = 0; i < count; i++) {
		arg = &args[i];
		if (arg->kind == VM_MASM_ARG_IMM)
			riscv_li(m, RV_A0 + i, arg->value);
		if (arg->kind == VM_MASM_ARG_SCRATCH)
			riscv_i(m, RV_OP_IMM, RV_F3_ADD, RV_A0 + i, RV_SP, (int32_t)VM_MASM_SCRATCH_AT((uint32_t)arg->value));
		if (arg->kind == VM_MASM_ARG_LOCAL)
			riscv_i(m, RV_OP_IMM, RV_F3_ADD, RV_A0 + i, RV_SP, (int32_t)VM_MASM_LOCAL_AT((uint32_t)arg->value));
	}

	/* Succeeded. */
	return 0;
}

#endif
