/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables of the riscv64 instruction decoder of the zedBSD objdump
 * command: the 32-bit instructions with the bits that fix each of them, the
 * names of the registers and of the rounding modes, and the names of the
 * control and status registers.
 *
 * Values referenced: [RVISA] The RISC-V Instruction Set Manual, Volume I:
 * Unprivileged Architecture, chapter "RV32/64G Instruction Set Listings" for
 * the fields of every instruction, the chapter "Zicsr" and "Zifencei" for
 * the control and status register instructions and fence.i, and the chapter
 * "Zihintpause"; [RVPRIV] Volume II: Privileged Architecture, the
 * instruction listing of the machine-level ISA and the control and status
 * register address map; [RVPSABI] the RISC-V ELF psABI specification,
 * chapter "Register Convention" for the ABI names of the registers.
 */

#include "userland/base/objdump/dis-riscv64.h"

/* The bits of the opcode (bits 6:0). */
#define DIS_RV_MASK_OPCODE	0x0000007FU

/* The opcode and funct3 (bits 14:12). */
#define DIS_RV_MASK_F3		0x0000707FU

/* The opcode, funct3 and funct7 (bits 31:25). */
#define DIS_RV_MASK_F7_F3	0xFE00707FU

/* The opcode and funct7, with funct3 left to a rounding mode. */
#define DIS_RV_MASK_F7		0xFE00007FU

/* The opcode, funct3, funct7 and rs2 (bits 24:20), which is a fixed number. */
#define DIS_RV_MASK_F7_RS2_F3	0xFFF0707FU

/* The opcode, funct7 and rs2, with funct3 left to a rounding mode. */
#define DIS_RV_MASK_F7_RS2	0xFFF0007FU

/* The opcode, funct3 and the funct6 of a shift (bits 31:26), which leaves bit 25 to the shift amount. */
#define DIS_RV_MASK_SHIFT	0xFC00707FU

/* The opcode, funct3 and funct5 (bits 31:27) of an atomic instruction, which leaves the ordering bits aq and rl and the register fields free. */
#define DIS_RV_MASK_AMO		0xF800707FU

/* The same with rs2 fixed to 0, for load-reserved. */
#define DIS_RV_MASK_LR		0xF9F0707FU

/* The opcode and the format of a fused multiply-add (bits 26:25), which leaves the rounding mode and the registers free. */
#define DIS_RV_MASK_FMA		0x0600007FU

/* Every bit: an instruction that has no operand. */
#define DIS_RV_MASK_ALL		0xFFFFFFFFU

/* The opcode, funct3, rd and rs1 (bits 19:0), which leaves the fm, pred and succ fields of fence free. */
#define DIS_RV_MASK_FENCE	0x000FFFFFU

/* The opcode, funct3, rd and funct7 of sfence.vma, which leaves rs1 and rs2 free. */
#define DIS_RV_MASK_SFENCE	0xFE007FFFU

/* The word with the given funct7, rs2, funct3 and opcode, and every other field 0. */
#define DIS_RV_MATCH(funct7, rs2, funct3, opcode) \
	(((uint32_t)(funct7) << 25) | ((uint32_t)(rs2) << 20) | ((uint32_t)(funct3) << 12) | (uint32_t)(opcode))

/* The word of an atomic instruction (opcode 0101111) with the given funct5 and funct3, and every other field 0. */
#define DIS_RV_MATCH_AMO(funct5, funct3) \
	(((uint32_t)(funct5) << 27) | ((uint32_t)(funct3) << 12) | 0x2FU)

/*
 * The ABI names of the integer registers.
 *
 * Values referenced: [RVPSABI] "Register Convention", the table of the integer registers.
 */
const char *const dis_rv_integer_registers[32] = {
	"zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2",
	"s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
	"a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7",
	"s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"
};

/*
 * The ABI names of the floating-point registers.
 *
 * Values referenced: [RVPSABI] "Register Convention", the table of the floating-point registers.
 */
const char *const dis_rv_float_registers[32] = {
	"ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7",
	"fs0", "fs1", "fa0", "fa1", "fa2", "fa3", "fa4", "fa5",
	"fa6", "fa7", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7",
	"fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11"
};

/*
 * The rounding modes in the order of the 3-bit field; 101 and 110 are reserved.
 *
 * Values referenced: [RVISA] Volume I, chapter "F Extension", the table of the rounding mode encoding.
 */
const char *const dis_rv_rounding_modes[8] = {
	"rne", "rtz", "rdn", "rup", "rmm", NULL, NULL, "dyn"
};

/*
 * The 32-bit instructions of RV64G (I, M, A, F, D, Zicsr, Zifencei) and the privileged instructions.
 */
const struct dis_rv_form dis_rv_forms[] = {
	/*
	 * LUI, AUIPC, JAL, JALR and the conditional branches (opcodes 0110111, 0010111, 1101111, 1100111 and 1100011).
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings" and Volume I, chapter "RV32I Base Integer Instruction Set", the instruction formats and the branch table.
	 */
	{ DIS_RV_MASK_OPCODE, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x37), "lui", DIS_RV_FMT_UPPER, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_OPCODE, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x17), "auipc", DIS_RV_FMT_UPPER, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_OPCODE, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x6F), "jal", DIS_RV_FMT_JAL, DIS_RV_RM_NONE, DIS_RV_ALIAS_JAL },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x67), "jalr", DIS_RV_FMT_JALR, DIS_RV_RM_NONE, DIS_RV_ALIAS_JALR },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x63), "beq", DIS_RV_FMT_BRANCH, DIS_RV_RM_NONE, DIS_RV_ALIAS_BEQ },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x1, 0x63), "bne", DIS_RV_FMT_BRANCH, DIS_RV_RM_NONE, DIS_RV_ALIAS_BNE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x4, 0x63), "blt", DIS_RV_FMT_BRANCH, DIS_RV_RM_NONE, DIS_RV_ALIAS_BLT },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x5, 0x63), "bge", DIS_RV_FMT_BRANCH, DIS_RV_RM_NONE, DIS_RV_ALIAS_BGE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x6, 0x63), "bltu", DIS_RV_FMT_BRANCH, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x7, 0x63), "bgeu", DIS_RV_FMT_BRANCH, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },

	/*
	 * Loads and stores of the integer registers (opcodes 0000011 and 0100011).
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x03), "lb", DIS_RV_FMT_LOAD, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x1, 0x03), "lh", DIS_RV_FMT_LOAD, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x2, 0x03), "lw", DIS_RV_FMT_LOAD, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x3, 0x03), "ld", DIS_RV_FMT_LOAD, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x4, 0x03), "lbu", DIS_RV_FMT_LOAD, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x5, 0x03), "lhu", DIS_RV_FMT_LOAD, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x6, 0x03), "lwu", DIS_RV_FMT_LOAD, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x23), "sb", DIS_RV_FMT_STORE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x1, 0x23), "sh", DIS_RV_FMT_STORE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x2, 0x23), "sw", DIS_RV_FMT_STORE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x3, 0x23), "sd", DIS_RV_FMT_STORE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },

	/*
	 * Register-immediate instructions (OP-IMM, opcode 0010011, and OP-IMM-32, opcode 0011011).  The shifts of OP-IMM have a 6-bit amount, so the funct field has 6 bits and the mask leaves bit 25 to the amount; the 32-bit shifts have a 5-bit amount and a 7-bit funct field.
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x13), "addi", DIS_RV_FMT_I, DIS_RV_RM_NONE, DIS_RV_ALIAS_ADDI },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x2, 0x13), "slti", DIS_RV_FMT_I, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x3, 0x13), "sltiu", DIS_RV_FMT_I, DIS_RV_RM_NONE, DIS_RV_ALIAS_SLTIU },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x4, 0x13), "xori", DIS_RV_FMT_I, DIS_RV_RM_NONE, DIS_RV_ALIAS_XORI },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x6, 0x13), "ori", DIS_RV_FMT_I, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x7, 0x13), "andi", DIS_RV_FMT_I, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_SHIFT, DIS_RV_MATCH(0x00, 0x00, 0x1, 0x13), "slli", DIS_RV_FMT_SHIFT, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_SHIFT, DIS_RV_MATCH(0x00, 0x00, 0x5, 0x13), "srli", DIS_RV_FMT_SHIFT, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_SHIFT, DIS_RV_MATCH(0x20, 0x00, 0x5, 0x13), "srai", DIS_RV_FMT_SHIFT, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x1B), "addiw", DIS_RV_FMT_I, DIS_RV_RM_NONE, DIS_RV_ALIAS_ADDIW },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x1, 0x1B), "slliw", DIS_RV_FMT_SHIFT, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x5, 0x1B), "srliw", DIS_RV_FMT_SHIFT, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x20, 0x00, 0x5, 0x1B), "sraiw", DIS_RV_FMT_SHIFT, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },

	/*
	 * Register-register instructions (OP, opcode 0110011, and OP-32, opcode 0111011).
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x33), "add", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_ADD },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x1, 0x33), "sll", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x2, 0x33), "slt", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x3, 0x33), "sltu", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_SLTU },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x4, 0x33), "xor", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x5, 0x33), "srl", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x6, 0x33), "or", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x7, 0x33), "and", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x20, 0x00, 0x0, 0x33), "sub", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_SUB },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x20, 0x00, 0x5, 0x33), "sra", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x3B), "addw", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x1, 0x3B), "sllw", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x00, 0x00, 0x5, 0x3B), "srlw", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x20, 0x00, 0x0, 0x3B), "subw", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x20, 0x00, 0x5, 0x3B), "sraw", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },

	/*
	 * The M extension (funct7 0000001 of OP and OP-32).
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x0, 0x33), "mul", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x1, 0x33), "mulh", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x2, 0x33), "mulhsu", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x3, 0x33), "mulhu", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x4, 0x33), "div", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x5, 0x33), "divu", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x6, 0x33), "rem", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x7, 0x33), "remu", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x0, 0x3B), "mulw", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x4, 0x3B), "divw", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x5, 0x3B), "divuw", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x6, 0x3B), "remw", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x01, 0x00, 0x7, 0x3B), "remuw", DIS_RV_FMT_R, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },

	/*
	 * The A extension (AMO, opcode 0101111; funct5 in bits 31:27, the ordering bits aq and rl in bits 26:25, funct3 the width: 010 word, 011 doubleword).  The ordering bits are not part of the fixed bits; lr has rs2 = 0.
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_LR, DIS_RV_MATCH_AMO(0x02, 0x2), "lr.w", DIS_RV_FMT_LR, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x03, 0x2), "sc.w", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x01, 0x2), "amoswap.w", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x00, 0x2), "amoadd.w", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x04, 0x2), "amoxor.w", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x0C, 0x2), "amoand.w", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x08, 0x2), "amoor.w", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x10, 0x2), "amomin.w", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x14, 0x2), "amomax.w", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x18, 0x2), "amominu.w", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x1C, 0x2), "amomaxu.w", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_LR, DIS_RV_MATCH_AMO(0x02, 0x3), "lr.d", DIS_RV_FMT_LR, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x03, 0x3), "sc.d", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x01, 0x3), "amoswap.d", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x00, 0x3), "amoadd.d", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x04, 0x3), "amoxor.d", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x0C, 0x3), "amoand.d", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x08, 0x3), "amoor.d", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x10, 0x3), "amomin.d", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x14, 0x3), "amomax.d", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x18, 0x3), "amominu.d", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_AMO, DIS_RV_MATCH_AMO(0x1C, 0x3), "amomaxu.d", DIS_RV_FMT_AMO, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },

	/*
	 * The F and D loads and stores (LOAD-FP, opcode 0000111, and STORE-FP, opcode 0100111; funct3 010 single, 011 double).
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x2, 0x07), "flw", DIS_RV_FMT_FLOAD, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x3, 0x07), "fld", DIS_RV_FMT_FLOAD, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x2, 0x27), "fsw", DIS_RV_FMT_FSTORE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x3, 0x27), "fsd", DIS_RV_FMT_FSTORE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },

	/*
	 * The fused multiply-add instructions (MADD 1000011, MSUB 1000111, NMSUB 1001011, NMADD 1001111; the format in bits 26:25: 00 single, 01 double; the rounding mode in funct3).
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_FMA, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x43), "fmadd.s", DIS_RV_FMT_FMA, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_FMA, DIS_RV_MATCH(0x01, 0x00, 0x0, 0x43), "fmadd.d", DIS_RV_FMT_FMA, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_FMA, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x47), "fmsub.s", DIS_RV_FMT_FMA, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_FMA, DIS_RV_MATCH(0x01, 0x00, 0x0, 0x47), "fmsub.d", DIS_RV_FMT_FMA, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_FMA, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x4B), "fnmsub.s", DIS_RV_FMT_FMA, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_FMA, DIS_RV_MATCH(0x01, 0x00, 0x0, 0x4B), "fnmsub.d", DIS_RV_FMT_FMA, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_FMA, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x4F), "fnmadd.s", DIS_RV_FMT_FMA, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_FMA, DIS_RV_MATCH(0x01, 0x00, 0x0, 0x4F), "fnmadd.d", DIS_RV_FMT_FMA, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },

	/*
	 * The floating-point arithmetic with a rounding mode (OP-FP, opcode 1010011; funct7 holds the operation in bits 6:2 and the format in bits 1:0: 00 single, 01 double).
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F7, DIS_RV_MATCH(0x00, 0x00, 0x0, 0x53), "fadd.s", DIS_RV_FMT_FR, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7, DIS_RV_MATCH(0x01, 0x00, 0x0, 0x53), "fadd.d", DIS_RV_FMT_FR, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7, DIS_RV_MATCH(0x04, 0x00, 0x0, 0x53), "fsub.s", DIS_RV_FMT_FR, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7, DIS_RV_MATCH(0x05, 0x00, 0x0, 0x53), "fsub.d", DIS_RV_FMT_FR, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7, DIS_RV_MATCH(0x08, 0x00, 0x0, 0x53), "fmul.s", DIS_RV_FMT_FR, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7, DIS_RV_MATCH(0x09, 0x00, 0x0, 0x53), "fmul.d", DIS_RV_FMT_FR, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7, DIS_RV_MATCH(0x0C, 0x00, 0x0, 0x53), "fdiv.s", DIS_RV_FMT_FR, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7, DIS_RV_MATCH(0x0D, 0x00, 0x0, 0x53), "fdiv.d", DIS_RV_FMT_FR, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x2C, 0x00, 0x0, 0x53), "fsqrt.s", DIS_RV_FMT_FR1, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x2D, 0x00, 0x0, 0x53), "fsqrt.d", DIS_RV_FMT_FR1, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },

	/*
	 * Sign injection, minimum and maximum, comparison and classification (funct3 chooses among the operations of one funct7).
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x10, 0x00, 0x0, 0x53), "fsgnj.s", DIS_RV_FMT_FR, DIS_RV_RM_NONE, DIS_RV_ALIAS_FSGNJ },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x10, 0x00, 0x1, 0x53), "fsgnjn.s", DIS_RV_FMT_FR, DIS_RV_RM_NONE, DIS_RV_ALIAS_FSGNJN },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x10, 0x00, 0x2, 0x53), "fsgnjx.s", DIS_RV_FMT_FR, DIS_RV_RM_NONE, DIS_RV_ALIAS_FSGNJX },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x14, 0x00, 0x0, 0x53), "fmin.s", DIS_RV_FMT_FR, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x14, 0x00, 0x1, 0x53), "fmax.s", DIS_RV_FMT_FR, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x50, 0x00, 0x2, 0x53), "feq.s", DIS_RV_FMT_FCMP, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x50, 0x00, 0x1, 0x53), "flt.s", DIS_RV_FMT_FCMP, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x50, 0x00, 0x0, 0x53), "fle.s", DIS_RV_FMT_FCMP, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2_F3, DIS_RV_MATCH(0x70, 0x00, 0x1, 0x53), "fclass.s", DIS_RV_FMT_X_F, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x11, 0x00, 0x0, 0x53), "fsgnj.d", DIS_RV_FMT_FR, DIS_RV_RM_NONE, DIS_RV_ALIAS_FSGNJ },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x11, 0x00, 0x1, 0x53), "fsgnjn.d", DIS_RV_FMT_FR, DIS_RV_RM_NONE, DIS_RV_ALIAS_FSGNJN },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x11, 0x00, 0x2, 0x53), "fsgnjx.d", DIS_RV_FMT_FR, DIS_RV_RM_NONE, DIS_RV_ALIAS_FSGNJX },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x15, 0x00, 0x0, 0x53), "fmin.d", DIS_RV_FMT_FR, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x15, 0x00, 0x1, 0x53), "fmax.d", DIS_RV_FMT_FR, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x51, 0x00, 0x2, 0x53), "feq.d", DIS_RV_FMT_FCMP, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x51, 0x00, 0x1, 0x53), "flt.d", DIS_RV_FMT_FCMP, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_F3, DIS_RV_MATCH(0x51, 0x00, 0x0, 0x53), "fle.d", DIS_RV_FMT_FCMP, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2_F3, DIS_RV_MATCH(0x71, 0x00, 0x1, 0x53), "fclass.d", DIS_RV_FMT_X_F, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },

	/*
	 * The conversions between the two floating formats: narrowing takes a rounding mode, widening is exact.
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x20, 0x01, 0x0, 0x53), "fcvt.s.d", DIS_RV_FMT_FR1, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x21, 0x00, 0x0, 0x53), "fcvt.d.s", DIS_RV_FMT_FR1, DIS_RV_RM_EXACT, DIS_RV_ALIAS_NONE },

	/*
	 * The conversions from a floating register to an integer register (rs2 chooses the integer type: 0 w, 1 wu, 2 l, 3 lu).
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x60, 0x00, 0x0, 0x53), "fcvt.w.s", DIS_RV_FMT_X_F, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x60, 0x01, 0x0, 0x53), "fcvt.wu.s", DIS_RV_FMT_X_F, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x60, 0x02, 0x0, 0x53), "fcvt.l.s", DIS_RV_FMT_X_F, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x60, 0x03, 0x0, 0x53), "fcvt.lu.s", DIS_RV_FMT_X_F, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x61, 0x00, 0x0, 0x53), "fcvt.w.d", DIS_RV_FMT_X_F, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x61, 0x01, 0x0, 0x53), "fcvt.wu.d", DIS_RV_FMT_X_F, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x61, 0x02, 0x0, 0x53), "fcvt.l.d", DIS_RV_FMT_X_F, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x61, 0x03, 0x0, 0x53), "fcvt.lu.d", DIS_RV_FMT_X_F, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },

	/*
	 * The conversions from an integer register to a floating register.  A 32-bit integer is always exact in a double, so those two are written without a rounding mode unless it is not rne.
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x68, 0x00, 0x0, 0x53), "fcvt.s.w", DIS_RV_FMT_F_X, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x68, 0x01, 0x0, 0x53), "fcvt.s.wu", DIS_RV_FMT_F_X, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x68, 0x02, 0x0, 0x53), "fcvt.s.l", DIS_RV_FMT_F_X, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x68, 0x03, 0x0, 0x53), "fcvt.s.lu", DIS_RV_FMT_F_X, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x69, 0x00, 0x0, 0x53), "fcvt.d.w", DIS_RV_FMT_F_X, DIS_RV_RM_EXACT, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x69, 0x01, 0x0, 0x53), "fcvt.d.wu", DIS_RV_FMT_F_X, DIS_RV_RM_EXACT, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x69, 0x02, 0x0, 0x53), "fcvt.d.l", DIS_RV_FMT_F_X, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2, DIS_RV_MATCH(0x69, 0x03, 0x0, 0x53), "fcvt.d.lu", DIS_RV_FMT_F_X, DIS_RV_RM_DYNAMIC, DIS_RV_ALIAS_NONE },

	/*
	 * The moves of the bits between the integer and the floating register files (funct3 000).
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings".
	 */
	{ DIS_RV_MASK_F7_RS2_F3, DIS_RV_MATCH(0x70, 0x00, 0x0, 0x53), "fmv.x.w", DIS_RV_FMT_X_F, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2_F3, DIS_RV_MATCH(0x71, 0x00, 0x0, 0x53), "fmv.x.d", DIS_RV_FMT_X_F, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2_F3, DIS_RV_MATCH(0x78, 0x00, 0x0, 0x53), "fmv.w.x", DIS_RV_FMT_F_X, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F7_RS2_F3, DIS_RV_MATCH(0x79, 0x00, 0x0, 0x53), "fmv.d.x", DIS_RV_FMT_F_X, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },

	/*
	 * The fences (MISC-MEM, opcode 0001111).  fence.tso (fm 1000, rw and rw) and pause (fence w, 0 of the pause hint) come before fence, whose fm must be 0; fence.i is the Zifencei instruction.
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings", the FENCE.TSO and pause rows, and [RVISA] Volume I, chapter "Zifencei Extension for Instruction-Fetch Fence".
	 */
	{ DIS_RV_MASK_ALL, 0x8330000FU, "fence.tso", DIS_RV_FMT_NONE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_ALL, 0x0100000FU, "pause", DIS_RV_FMT_NONE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_FENCE, 0x0000000FU, "fence", DIS_RV_FMT_FENCE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_ALL, 0x0000100FU, "fence.i", DIS_RV_FMT_NONE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },

	/*
	 * The environment calls, the privileged instructions and the Zicsr instructions (SYSTEM, opcode 1110011).  sfence.vma has funct7 0001001 and rd = 0; its two registers are the operands.
	 *
	 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set Listings" and [RVPRIV] Volume II, chapter "Machine-Level ISA" (the privileged instruction listing).
	 */
	{ DIS_RV_MASK_ALL, 0x00000073U, "ecall", DIS_RV_FMT_NONE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_ALL, 0x00100073U, "ebreak", DIS_RV_FMT_NONE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_ALL, 0x10200073U, "sret", DIS_RV_FMT_NONE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_ALL, 0x30200073U, "mret", DIS_RV_FMT_NONE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_ALL, 0x10500073U, "wfi", DIS_RV_FMT_NONE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_SFENCE, 0x12000073U, "sfence.vma", DIS_RV_FMT_SFENCE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x1, 0x73), "csrrw", DIS_RV_FMT_CSR, DIS_RV_RM_NONE, DIS_RV_ALIAS_CSRRW },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x2, 0x73), "csrrs", DIS_RV_FMT_CSR, DIS_RV_RM_NONE, DIS_RV_ALIAS_CSRRS },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x3, 0x73), "csrrc", DIS_RV_FMT_CSR, DIS_RV_RM_NONE, DIS_RV_ALIAS_CSRRC },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x5, 0x73), "csrrwi", DIS_RV_FMT_CSRI, DIS_RV_RM_NONE, DIS_RV_ALIAS_CSRRWI },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x6, 0x73), "csrrsi", DIS_RV_FMT_CSRI, DIS_RV_RM_NONE, DIS_RV_ALIAS_CSRRSI },
	{ DIS_RV_MASK_F3, DIS_RV_MATCH(0x00, 0x00, 0x7, 0x73), "csrrci", DIS_RV_FMT_CSRI, DIS_RV_RM_NONE, DIS_RV_ALIAS_CSRRCI },

	/* The end of the table. */
	{ 0, 0, NULL, DIS_RV_FMT_NONE, DIS_RV_RM_NONE, DIS_RV_ALIAS_NONE }
};

/*
 * The names of the control and status registers.
 *
 * Values referenced: [RVPRIV] "Control and Status Register Listing" of the
 * machine-level ISA chapter and the supervisor-level ISA chapter; [RVISA]
 * Volume I, chapter "Zicsr" and the counter CSRs of "Zicntr" and "Zihpm";
 * the debug registers of the debug specification's CSR table.  Only the
 * even numbered pmpcfg registers exist on RV64, so the odd ones have no name.
 */
const struct dis_rv_csr dis_rv_csrs[] = {
	{ 0x001, "fflags" },
	{ 0x002, "frm" },
	{ 0x003, "fcsr" },
	{ 0x100, "sstatus" },
	{ 0x104, "sie" },
	{ 0x105, "stvec" },
	{ 0x106, "scounteren" },
	{ 0x10A, "senvcfg" },
	{ 0x140, "sscratch" },
	{ 0x141, "sepc" },
	{ 0x142, "scause" },
	{ 0x143, "stval" },
	{ 0x144, "sip" },
	{ 0x14D, "stimecmp" },
	{ 0x180, "satp" },
	{ 0x300, "mstatus" },
	{ 0x301, "misa" },
	{ 0x302, "medeleg" },
	{ 0x303, "mideleg" },
	{ 0x304, "mie" },
	{ 0x305, "mtvec" },
	{ 0x306, "mcounteren" },
	{ 0x30A, "menvcfg" },
	{ 0x320, "mcountinhibit" },
	{ 0x323, "mhpmevent3" },
	{ 0x324, "mhpmevent4" },
	{ 0x325, "mhpmevent5" },
	{ 0x326, "mhpmevent6" },
	{ 0x327, "mhpmevent7" },
	{ 0x328, "mhpmevent8" },
	{ 0x329, "mhpmevent9" },
	{ 0x32A, "mhpmevent10" },
	{ 0x32B, "mhpmevent11" },
	{ 0x32C, "mhpmevent12" },
	{ 0x32D, "mhpmevent13" },
	{ 0x32E, "mhpmevent14" },
	{ 0x32F, "mhpmevent15" },
	{ 0x330, "mhpmevent16" },
	{ 0x331, "mhpmevent17" },
	{ 0x332, "mhpmevent18" },
	{ 0x333, "mhpmevent19" },
	{ 0x334, "mhpmevent20" },
	{ 0x335, "mhpmevent21" },
	{ 0x336, "mhpmevent22" },
	{ 0x337, "mhpmevent23" },
	{ 0x338, "mhpmevent24" },
	{ 0x339, "mhpmevent25" },
	{ 0x33A, "mhpmevent26" },
	{ 0x33B, "mhpmevent27" },
	{ 0x33C, "mhpmevent28" },
	{ 0x33D, "mhpmevent29" },
	{ 0x33E, "mhpmevent30" },
	{ 0x33F, "mhpmevent31" },
	{ 0x340, "mscratch" },
	{ 0x341, "mepc" },
	{ 0x342, "mcause" },
	{ 0x343, "mtval" },
	{ 0x344, "mip" },
	{ 0x34A, "mtinst" },
	{ 0x34B, "mtval2" },
	{ 0x3A0, "pmpcfg0" },
	{ 0x3A2, "pmpcfg2" },
	{ 0x3A4, "pmpcfg4" },
	{ 0x3A6, "pmpcfg6" },
	{ 0x3A8, "pmpcfg8" },
	{ 0x3AA, "pmpcfg10" },
	{ 0x3AC, "pmpcfg12" },
	{ 0x3AE, "pmpcfg14" },
	{ 0x3B0, "pmpaddr0" },
	{ 0x3B1, "pmpaddr1" },
	{ 0x3B2, "pmpaddr2" },
	{ 0x3B3, "pmpaddr3" },
	{ 0x3B4, "pmpaddr4" },
	{ 0x3B5, "pmpaddr5" },
	{ 0x3B6, "pmpaddr6" },
	{ 0x3B7, "pmpaddr7" },
	{ 0x3B8, "pmpaddr8" },
	{ 0x3B9, "pmpaddr9" },
	{ 0x3BA, "pmpaddr10" },
	{ 0x3BB, "pmpaddr11" },
	{ 0x3BC, "pmpaddr12" },
	{ 0x3BD, "pmpaddr13" },
	{ 0x3BE, "pmpaddr14" },
	{ 0x3BF, "pmpaddr15" },
	{ 0x3C0, "pmpaddr16" },
	{ 0x3C1, "pmpaddr17" },
	{ 0x3C2, "pmpaddr18" },
	{ 0x3C3, "pmpaddr19" },
	{ 0x3C4, "pmpaddr20" },
	{ 0x3C5, "pmpaddr21" },
	{ 0x3C6, "pmpaddr22" },
	{ 0x3C7, "pmpaddr23" },
	{ 0x3C8, "pmpaddr24" },
	{ 0x3C9, "pmpaddr25" },
	{ 0x3CA, "pmpaddr26" },
	{ 0x3CB, "pmpaddr27" },
	{ 0x3CC, "pmpaddr28" },
	{ 0x3CD, "pmpaddr29" },
	{ 0x3CE, "pmpaddr30" },
	{ 0x3CF, "pmpaddr31" },
	{ 0x3D0, "pmpaddr32" },
	{ 0x3D1, "pmpaddr33" },
	{ 0x3D2, "pmpaddr34" },
	{ 0x3D3, "pmpaddr35" },
	{ 0x3D4, "pmpaddr36" },
	{ 0x3D5, "pmpaddr37" },
	{ 0x3D6, "pmpaddr38" },
	{ 0x3D7, "pmpaddr39" },
	{ 0x3D8, "pmpaddr40" },
	{ 0x3D9, "pmpaddr41" },
	{ 0x3DA, "pmpaddr42" },
	{ 0x3DB, "pmpaddr43" },
	{ 0x3DC, "pmpaddr44" },
	{ 0x3DD, "pmpaddr45" },
	{ 0x3DE, "pmpaddr46" },
	{ 0x3DF, "pmpaddr47" },
	{ 0x3E0, "pmpaddr48" },
	{ 0x3E1, "pmpaddr49" },
	{ 0x3E2, "pmpaddr50" },
	{ 0x3E3, "pmpaddr51" },
	{ 0x3E4, "pmpaddr52" },
	{ 0x3E5, "pmpaddr53" },
	{ 0x3E6, "pmpaddr54" },
	{ 0x3E7, "pmpaddr55" },
	{ 0x3E8, "pmpaddr56" },
	{ 0x3E9, "pmpaddr57" },
	{ 0x3EA, "pmpaddr58" },
	{ 0x3EB, "pmpaddr59" },
	{ 0x3EC, "pmpaddr60" },
	{ 0x3ED, "pmpaddr61" },
	{ 0x3EE, "pmpaddr62" },
	{ 0x3EF, "pmpaddr63" },
	{ 0x5A8, "scontext" },
	{ 0x747, "mseccfg" },
	{ 0x7A0, "tselect" },
	{ 0x7A1, "tdata1" },
	{ 0x7A2, "tdata2" },
	{ 0x7A3, "tdata3" },
	{ 0x7B0, "dcsr" },
	{ 0x7B1, "dpc" },
	{ 0x7B2, "dscratch0" },
	{ 0x7B3, "dscratch1" },
	{ 0xB00, "mcycle" },
	{ 0xB02, "minstret" },
	{ 0xB03, "mhpmcounter3" },
	{ 0xB04, "mhpmcounter4" },
	{ 0xB05, "mhpmcounter5" },
	{ 0xB06, "mhpmcounter6" },
	{ 0xB07, "mhpmcounter7" },
	{ 0xB08, "mhpmcounter8" },
	{ 0xB09, "mhpmcounter9" },
	{ 0xB0A, "mhpmcounter10" },
	{ 0xB0B, "mhpmcounter11" },
	{ 0xB0C, "mhpmcounter12" },
	{ 0xB0D, "mhpmcounter13" },
	{ 0xB0E, "mhpmcounter14" },
	{ 0xB0F, "mhpmcounter15" },
	{ 0xB10, "mhpmcounter16" },
	{ 0xB11, "mhpmcounter17" },
	{ 0xB12, "mhpmcounter18" },
	{ 0xB13, "mhpmcounter19" },
	{ 0xB14, "mhpmcounter20" },
	{ 0xB15, "mhpmcounter21" },
	{ 0xB16, "mhpmcounter22" },
	{ 0xB17, "mhpmcounter23" },
	{ 0xB18, "mhpmcounter24" },
	{ 0xB19, "mhpmcounter25" },
	{ 0xB1A, "mhpmcounter26" },
	{ 0xB1B, "mhpmcounter27" },
	{ 0xB1C, "mhpmcounter28" },
	{ 0xB1D, "mhpmcounter29" },
	{ 0xB1E, "mhpmcounter30" },
	{ 0xB1F, "mhpmcounter31" },
	{ 0xC00, "cycle" },
	{ 0xC01, "time" },
	{ 0xC02, "instret" },
	{ 0xC03, "hpmcounter3" },
	{ 0xC04, "hpmcounter4" },
	{ 0xC05, "hpmcounter5" },
	{ 0xC06, "hpmcounter6" },
	{ 0xC07, "hpmcounter7" },
	{ 0xC08, "hpmcounter8" },
	{ 0xC09, "hpmcounter9" },
	{ 0xC0A, "hpmcounter10" },
	{ 0xC0B, "hpmcounter11" },
	{ 0xC0C, "hpmcounter12" },
	{ 0xC0D, "hpmcounter13" },
	{ 0xC0E, "hpmcounter14" },
	{ 0xC0F, "hpmcounter15" },
	{ 0xC10, "hpmcounter16" },
	{ 0xC11, "hpmcounter17" },
	{ 0xC12, "hpmcounter18" },
	{ 0xC13, "hpmcounter19" },
	{ 0xC14, "hpmcounter20" },
	{ 0xC15, "hpmcounter21" },
	{ 0xC16, "hpmcounter22" },
	{ 0xC17, "hpmcounter23" },
	{ 0xC18, "hpmcounter24" },
	{ 0xC19, "hpmcounter25" },
	{ 0xC1A, "hpmcounter26" },
	{ 0xC1B, "hpmcounter27" },
	{ 0xC1C, "hpmcounter28" },
	{ 0xC1D, "hpmcounter29" },
	{ 0xC1E, "hpmcounter30" },
	{ 0xC1F, "hpmcounter31" },
	{ 0xF11, "mvendorid" },
	{ 0xF12, "marchid" },
	{ 0xF13, "mimpid" },
	{ 0xF14, "mhartid" },
	{ 0xF15, "mconfigptr" },

	/* The end of the table. */
	{ 0, NULL }
};
