/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The riscv64 instruction encoder of the assembler: the R, I, S, B, U and J
 * formats with their immediate scattering, the pseudo-instructions (li, la,
 * call, tail and the others) expanded into real ones, the %modifiers of
 * relocated fields, and constant materialization shared with the code
 * generator.
 *
 * Every instruction is one 32-bit word; the compressed instructions are not
 * produced and not accepted.  The table rv_forms has one row for each written
 * shape of each real instruction: its format, the fixed bits (opcode, funct3,
 * funct7 or the format's own constant fields) and what each written operand
 * is.  The first row of a mnemonic whose operands fit wins.  The table
 * rv_pseudos names the pseudo-instructions, each of which is rewritten into
 * real instructions by rv_expand_pseudo.  An immediate that is a symbol
 * leaves its field clear and becomes a fixup: the branch, jump and call
 * pairs that close inside one object are patched by the assembler, the
 * %hi, %lo, %pcrel_hi, %pcrel_lo, %got_pcrel_hi and %tprel relocations stay
 * for the linker.
 *
 * Operand syntax: x0..x31 and the ABI names (fp is s0), f0..f31 and the
 * floating ABI names; an expression, with or without a %name(expression)
 * modifier; "offset(base)" or "(base)" for memory; a rounding mode name
 * (rne rtz rdn rup rmm dyn) after the operands of a floating instruction;
 * and a set of the letters i, o, r and w for a fence.  The names of the
 * rounding modes and of the fence sets are read as such only after a
 * floating mnemonic or a fence, so they remain usable as symbols elsewhere.
 * The assembler's own part is at the end of the file.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

static int rv_as_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);
static int rv_as_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
static unsigned rv_as_modifier(const char *name);
static int rv_as_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);
static uint32_t rv_as_data_reloc(unsigned size, int pc_relative, unsigned modifier);
static int rv_as_fill_code(unsigned char *out, size_t size);
static int rv_as_fill_code_at(struct as_ctx *ctx, unsigned char *out, size_t size);
static int rv_as_is_tls_reloc(uint32_t type);

/*
 * The numbers of the modifiers in as_expr.modifier.  1 is the number every
 * target keeps for the @plt suffix; the others are the %name(expression)
 * forms.
 */
#define RV_MOD_PLT		1U
#define RV_MOD_GOT_PCREL_HI	2U
#define RV_MOD_TLS_IE_PCREL_HI	3U
#define RV_MOD_TLS_GD_PCREL_HI	4U
#define RV_MOD_PCREL_HI		5U
#define RV_MOD_PCREL_LO		6U
#define RV_MOD_HI		7U
#define RV_MOD_LO		8U
#define RV_MOD_TPREL_HI		9U
#define RV_MOD_TPREL_LO		10U
#define RV_MOD_TPREL_ADD	11U

/* The word of the nop instruction (addi x0, x0, 0), which pads code. */
#define RV_NOP_WORD		0x00000013U

/* The halfword of the compressed nop instruction (c.nop), which pads 2-byte gaps. */
#define RV_CNOP_HALF		0x0001U

/* Target state slots in as_ctx.target_state for .option rvc/norvc/push/pop. */
#define RV_STATE_NORVC		0U
#define RV_STATE_OPT_DEPTH	1U
#define RV_STATE_OPT_STACK	2U
#define RV_OPTION_STACK_MAX	32

/* The rounding mode field value that means "use the dynamic rounding mode register". */
#define RV_RM_DEFAULT		7U

/* Which kinds of name the operand parser reads as something other than a symbol. */
#define RV_NAMES_ROUND		1U
#define RV_NAMES_FENCE		2U
#define RV_NAMES_SYMBOL		4U
#define RV_NAMES_CSR		8U

/* The largest value of an unsigned 32-bit field, as a signed 64-bit number. */
#define RV_UINT32_MAX		((int64_t)0xFFFFFFFFU)

/* The longest mnemonic or modifier name the encoder looks up. */
#define RV_NAME_MAX		32

/*
 * The instruction formats of the base ISA and the extensions used.
 */
enum rv_format {
	RV_FMT_R, RV_FMT_I, RV_FMT_S, RV_FMT_B, RV_FMT_U, RV_FMT_J,
	RV_FMT_I_SHIFT64,	/* slli/srli/srai: shamt[5:0], funct6 in imm[11:6] */
	RV_FMT_I_SHIFT32,	/* slliw/srliw/sraiw: shamt[4:0], funct7 in imm[11:5] */
	RV_FMT_R_RM,		/* floating arithmetic and conversions with a rounding-mode funct3 */
	RV_FMT_R_UNARY,		/* floating with a fixed rs2 field (conversions, moves) */
	RV_FMT_AMO,		/* funct5, aq, rl */
	RV_FMT_FENCE,
	RV_FMT_SYSTEM,		/* ecall, ebreak, sret, mret, wfi: fixed words */
	RV_FMT_CSR		/* csr in bits 31:20, rs1 or a 5-bit immediate in 19:15, funct3, rd */
};

/*
 * What one written operand position accepts.
 */
enum rv_form_operand {
	RV_FO_NONE, RV_FO_XD, RV_FO_XS1, RV_FO_XS2, RV_FO_FD, RV_FO_FS1, RV_FO_FS2,
	RV_FO_IMM12, RV_FO_IMM20, RV_FO_SHAMT6, RV_FO_SHAMT5,
	RV_FO_MEM,		/* imm12(xs1) */
	RV_FO_MEM0,		/* (xs1) only: lr, sc, amo */
	RV_FO_BTARGET, RV_FO_JTARGET, RV_FO_RM, RV_FO_FENCE_PRED, RV_FO_FENCE_SUCC,
	RV_FO_CSR,		/* a CSR name or a constant from 0 to 4095 */
	RV_FO_UIMM5		/* a constant from 0 to 31 */
};

/*
 * The pseudo-instructions, one number for each mnemonic (the three that also
 * name a real instruction, jal, jalr and fence, are told apart by their
 * operands).
 */
enum rv_pseudo_kind {
	RV_PS_NOP, RV_PS_MV, RV_PS_LI, RV_PS_LA, RV_PS_LLA, RV_PS_NEG, RV_PS_NOT,
	RV_PS_SEQZ, RV_PS_SNEZ, RV_PS_SEXTW, RV_PS_J, RV_PS_JAL, RV_PS_JALR,
	RV_PS_JR, RV_PS_RET, RV_PS_CALL, RV_PS_TAIL, RV_PS_FENCE,
	RV_PS_BEQZ, RV_PS_BNEZ, RV_PS_BLEZ, RV_PS_BGEZ, RV_PS_BLTZ, RV_PS_BGTZ,
	RV_PS_BGT, RV_PS_BLE, RV_PS_BGTU, RV_PS_BLEU,
	RV_PS_FMV_S, RV_PS_FMV_D, RV_PS_FNEG_S, RV_PS_FNEG_D, RV_PS_FABS_S, RV_PS_FABS_D,
	RV_PS_CSRR, RV_PS_CSRW, RV_PS_CSRS, RV_PS_CSRC, RV_PS_CSRWI, RV_PS_CSRSI, RV_PS_CSRCI,
	RV_PS_RDTIME, RV_PS_RDCYCLE, RV_PS_RDINSTRET, RV_PS_FRCSR, RV_PS_FSCSR
};

/*
 * Where an immediate of an instruction is written, which decides what a
 * modifier on it means and which relocation a symbol in it needs.
 */
enum rv_placement {
	RV_PLACE_I12,		/* the 12-bit field of the I format */
	RV_PLACE_S12,		/* the split 12-bit field of the S format */
	RV_PLACE_LUI,		/* the 20-bit field of lui */
	RV_PLACE_AUIPC,		/* the 20-bit field of auipc */
	RV_PLACE_BRANCH,	/* the offset of a conditional branch */
	RV_PLACE_JAL,		/* the offset of jal */
	RV_PLACE_TPREL_ADD	/* the marker operand of the thread-pointer add */
};

/*
 * One encodable real instruction, a row of the constant table of forms.
 */
struct rv_form {
	const char *mnemonic;		/* "addi", "fcvt.l.d", "amoadd.w" (the .aq/.rl suffix is parsed separately) */
	unsigned char format;		/* enum rv_format */
	unsigned char opcode;		/* bits 6..0 */
	unsigned char funct3;		/* bits 14..12; for RV_FMT_R_RM the default when no rm is written is DYN */
	unsigned char funct7;		/* bits 31..25 (R), funct6 for SHIFT64, funct5 for AMO (bits 31..27), fm for FENCE */
	unsigned char rs2_fixed;	/* R_UNARY: the fixed rs2 field; SYSTEM: the low 8 bits of the fixed imm12 (funct7 holds the rest); FENCE with no operands: pred << 4 | succ; 0xff when rs2 is an operand */
	unsigned char operand_count;
	unsigned char operands[4];	/* enum rv_form_operand in written order */
	unsigned char rm_fixed;		/* 0xff: rm from the operand or DYN; else forced (fmv, fsgnj, feq...) */
};

/*
 * One pseudo-instruction and how it expands, a row of a constant table.
 */
struct rv_pseudo {
	const char *mnemonic;
	unsigned char kind;		/* enum rv_pseudo_kind: the expansion procedure */
	unsigned char operand_count;
	unsigned char operands[3];	/* enum rv_form_operand, as for the rows of rv_forms */
};

/*
 * One register name and its id, for the parser.
 */
struct rv_register_name {
	const char *name;
	cg_reg reg;
};

/*
 * One name and the number it stands for: a %modifier or a rounding mode.
 */
struct rv_name_number {
	const char *name;
	unsigned number;
};

/*
 * What the operands of one real instruction supply to the word being built.
 */
struct rv_fields {
	unsigned rd;
	unsigned rs1;
	unsigned rs2;
	unsigned rm;
	unsigned pred;
	unsigned succ;
	const struct as_expr *csr;		/* the written CSR, or NULL */
	const struct as_expr *immediate;	/* the written immediate, memory offset or target, or NULL */
};

/*
 * The real instructions, in the order the matcher tries them: the rows of a
 * mnemonic are adjacent and the first one whose operands fit wins.  A row
 * whose last operand is the rounding mode also accepts the instruction
 * without it.
 */
static const struct rv_form rv_forms[] = {
	/*
	 * LUI, AUIPC, JAL, JALR and the conditional branches.
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "lui", RV_FMT_U, 0x37, 0x0, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_IMM20, 0, 0 }, 0xFF },
	{ "auipc", RV_FMT_U, 0x17, 0x0, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_IMM20, 0, 0 }, 0xFF },
	{ "jal", RV_FMT_J, 0x6F, 0x0, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_JTARGET, 0, 0 }, 0xFF },
	{ "jalr", RV_FMT_I, 0x67, 0x0, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "beq", RV_FMT_B, 0x63, 0x0, 0x00, 0xFF, 3, { RV_FO_XS1, RV_FO_XS2, RV_FO_BTARGET, 0 }, 0xFF },
	{ "bne", RV_FMT_B, 0x63, 0x1, 0x00, 0xFF, 3, { RV_FO_XS1, RV_FO_XS2, RV_FO_BTARGET, 0 }, 0xFF },
	{ "blt", RV_FMT_B, 0x63, 0x4, 0x00, 0xFF, 3, { RV_FO_XS1, RV_FO_XS2, RV_FO_BTARGET, 0 }, 0xFF },
	{ "bge", RV_FMT_B, 0x63, 0x5, 0x00, 0xFF, 3, { RV_FO_XS1, RV_FO_XS2, RV_FO_BTARGET, 0 }, 0xFF },
	{ "bltu", RV_FMT_B, 0x63, 0x6, 0x00, 0xFF, 3, { RV_FO_XS1, RV_FO_XS2, RV_FO_BTARGET, 0 }, 0xFF },
	{ "bgeu", RV_FMT_B, 0x63, 0x7, 0x00, 0xFF, 3, { RV_FO_XS1, RV_FO_XS2, RV_FO_BTARGET, 0 }, 0xFF },

	/*
	 * Loads and stores of the base integer registers.
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "lb", RV_FMT_I, 0x03, 0x0, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "lh", RV_FMT_I, 0x03, 0x1, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "lw", RV_FMT_I, 0x03, 0x2, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "ld", RV_FMT_I, 0x03, 0x3, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "lbu", RV_FMT_I, 0x03, 0x4, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "lhu", RV_FMT_I, 0x03, 0x5, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "lwu", RV_FMT_I, 0x03, 0x6, 0x00, 0xFF, 2, { RV_FO_XD, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "sb", RV_FMT_S, 0x23, 0x0, 0x00, 0xFF, 2, { RV_FO_XS2, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "sh", RV_FMT_S, 0x23, 0x1, 0x00, 0xFF, 2, { RV_FO_XS2, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "sw", RV_FMT_S, 0x23, 0x2, 0x00, 0xFF, 2, { RV_FO_XS2, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "sd", RV_FMT_S, 0x23, 0x3, 0x00, 0xFF, 2, { RV_FO_XS2, RV_FO_MEM, 0, 0 }, 0xFF },

	/*
	 * Register-immediate instructions, OP-IMM (opcode 0010011) and OP-IMM-32 (0011011).
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "addi", RV_FMT_I, 0x13, 0x0, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_IMM12, 0 }, 0xFF },
	{ "slti", RV_FMT_I, 0x13, 0x2, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_IMM12, 0 }, 0xFF },
	{ "sltiu", RV_FMT_I, 0x13, 0x3, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_IMM12, 0 }, 0xFF },
	{ "xori", RV_FMT_I, 0x13, 0x4, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_IMM12, 0 }, 0xFF },
	{ "ori", RV_FMT_I, 0x13, 0x6, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_IMM12, 0 }, 0xFF },
	{ "andi", RV_FMT_I, 0x13, 0x7, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_IMM12, 0 }, 0xFF },
	{ "slli", RV_FMT_I_SHIFT64, 0x13, 0x1, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_SHAMT6, 0 }, 0xFF },
	{ "srli", RV_FMT_I_SHIFT64, 0x13, 0x5, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_SHAMT6, 0 }, 0xFF },
	{ "srai", RV_FMT_I_SHIFT64, 0x13, 0x5, 0x10, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_SHAMT6, 0 }, 0xFF },
	{ "addiw", RV_FMT_I, 0x1B, 0x0, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_IMM12, 0 }, 0xFF },
	{ "slliw", RV_FMT_I_SHIFT32, 0x1B, 0x1, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_SHAMT5, 0 }, 0xFF },
	{ "srliw", RV_FMT_I_SHIFT32, 0x1B, 0x5, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_SHAMT5, 0 }, 0xFF },
	{ "sraiw", RV_FMT_I_SHIFT32, 0x1B, 0x5, 0x20, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_SHAMT5, 0 }, 0xFF },

	/*
	 * Register-register instructions, OP (opcode 0110011) and OP-32 (0111011).
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "add", RV_FMT_R, 0x33, 0x0, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "add", RV_FMT_R, 0x33, 0x0, 0x00, 0xFF, 4, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, RV_FO_IMM12 }, 0xFF },
	{ "sub", RV_FMT_R, 0x33, 0x0, 0x20, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "sll", RV_FMT_R, 0x33, 0x1, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "slt", RV_FMT_R, 0x33, 0x2, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "sltu", RV_FMT_R, 0x33, 0x3, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "xor", RV_FMT_R, 0x33, 0x4, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "srl", RV_FMT_R, 0x33, 0x5, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "sra", RV_FMT_R, 0x33, 0x5, 0x20, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "or", RV_FMT_R, 0x33, 0x6, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "and", RV_FMT_R, 0x33, 0x7, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "addw", RV_FMT_R, 0x3B, 0x0, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "subw", RV_FMT_R, 0x3B, 0x0, 0x20, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "sllw", RV_FMT_R, 0x3B, 0x1, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "srlw", RV_FMT_R, 0x3B, 0x5, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "sraw", RV_FMT_R, 0x3B, 0x5, 0x20, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },

	/*
	 * FENCE and the environment instructions; fence.tso has the fixed field fm = 1000 and the sets rw, rw (the byte rs2 holds pred and succ).
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "fence", RV_FMT_FENCE, 0x0F, 0x0, 0x00, 0xFF, 2, { RV_FO_FENCE_PRED, RV_FO_FENCE_SUCC, 0, 0 }, 0xFF },
	{ "fence.tso", RV_FMT_FENCE, 0x0F, 0x0, 0x08, 0x33, 0, { 0, 0, 0, 0 }, 0xFF },
	{ "ecall", RV_FMT_SYSTEM, 0x73, 0x0, 0x00, 0x00, 0, { 0, 0, 0, 0 }, 0xFF },
	{ "ebreak", RV_FMT_SYSTEM, 0x73, 0x0, 0x00, 0x01, 0, { 0, 0, 0, 0 }, 0xFF },

	/*
	 * The privileged instructions a supervisor uses: the trap returns and wfi are fixed words, sfence.vma takes
	 * rs1 and rs2, each x0 when not written.
	 *
	 * Values referenced: the RISC-V privileged architecture manual, "Supervisor Instructions" and its instruction
	 * listing (SRET 0x10200073, MRET 0x30200073, WFI 0x10500073, SFENCE.VMA funct7 0001001, rd = 0).
	 */
	{ "sret", RV_FMT_SYSTEM, 0x73, 0x0, 0x08, 0x02, 0, { 0, 0, 0, 0 }, 0xFF },
	{ "mret", RV_FMT_SYSTEM, 0x73, 0x0, 0x18, 0x02, 0, { 0, 0, 0, 0 }, 0xFF },
	{ "wfi", RV_FMT_SYSTEM, 0x73, 0x0, 0x08, 0x05, 0, { 0, 0, 0, 0 }, 0xFF },
	{ "sfence.vma", RV_FMT_R, 0x73, 0x0, 0x09, 0xFF, 0, { 0, 0, 0, 0 }, 0xFF },
	{ "sfence.vma", RV_FMT_R, 0x73, 0x0, 0x09, 0xFF, 1, { RV_FO_XS1, 0, 0, 0 }, 0xFF },
	{ "sfence.vma", RV_FMT_R, 0x73, 0x0, 0x09, 0xFF, 2, { RV_FO_XS1, RV_FO_XS2, 0, 0 }, 0xFF },

	/*
	 * FENCE.I (the same opcode as fence with funct3 001 and no field set) and PAUSE (a fence with pred = W and succ = 0).
	 *
	 * Values referenced: [RVISA] chapter "Zifencei" Instruction-Fetch Fence, and chapter "Zihintpause" (PAUSE is encoded as FENCE with pred = W, succ = 0, fm = 0).
	 */
	{ "fence.i", RV_FMT_FENCE, 0x0F, 0x1, 0x00, 0x00, 0, { 0, 0, 0, 0 }, 0xFF },
	{ "pause", RV_FMT_FENCE, 0x0F, 0x0, 0x00, 0x10, 0, { 0, 0, 0, 0 }, 0xFF },

	/*
	 * The Zicsr instructions (SYSTEM opcode 1110011): the CSR is in bits 31:20, rs1 or a 5-bit immediate in 19:15, funct3 selects the operation.
	 *
	 * Values referenced: [RVISA] chapter "Zicsr", Control and Status Register Instructions (CSRRW 001, CSRRS 010, CSRRC 011, CSRRWI 101, CSRRSI 110, CSRRCI 111).
	 */
	{ "csrrw", RV_FMT_CSR, 0x73, 0x1, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_CSR, RV_FO_XS1, 0 }, 0xFF },
	{ "csrrs", RV_FMT_CSR, 0x73, 0x2, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_CSR, RV_FO_XS1, 0 }, 0xFF },
	{ "csrrc", RV_FMT_CSR, 0x73, 0x3, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_CSR, RV_FO_XS1, 0 }, 0xFF },
	{ "csrrwi", RV_FMT_CSR, 0x73, 0x5, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_CSR, RV_FO_UIMM5, 0 }, 0xFF },
	{ "csrrsi", RV_FMT_CSR, 0x73, 0x6, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_CSR, RV_FO_UIMM5, 0 }, 0xFF },
	{ "csrrci", RV_FMT_CSR, 0x73, 0x7, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_CSR, RV_FO_UIMM5, 0 }, 0xFF },

	/*
	 * The M extension: OP (funct7 0000001) and OP-32.
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "mul", RV_FMT_R, 0x33, 0x0, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "mulh", RV_FMT_R, 0x33, 0x1, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "mulhsu", RV_FMT_R, 0x33, 0x2, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "mulhu", RV_FMT_R, 0x33, 0x3, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "div", RV_FMT_R, 0x33, 0x4, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "divu", RV_FMT_R, 0x33, 0x5, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "rem", RV_FMT_R, 0x33, 0x6, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "remu", RV_FMT_R, 0x33, 0x7, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "mulw", RV_FMT_R, 0x3B, 0x0, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "divw", RV_FMT_R, 0x3B, 0x4, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "divuw", RV_FMT_R, 0x3B, 0x5, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "remw", RV_FMT_R, 0x3B, 0x6, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },
	{ "remuw", RV_FMT_R, 0x3B, 0x7, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS1, RV_FO_XS2, 0 }, 0xFF },

	/*
	 * F and D loads and stores (LOAD-FP 0000111, STORE-FP 0100111).
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "flw", RV_FMT_I, 0x07, 0x2, 0x00, 0xFF, 2, { RV_FO_FD, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "fld", RV_FMT_I, 0x07, 0x3, 0x00, 0xFF, 2, { RV_FO_FD, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "fsw", RV_FMT_S, 0x27, 0x2, 0x00, 0xFF, 2, { RV_FO_FS2, RV_FO_MEM, 0, 0 }, 0xFF },
	{ "fsd", RV_FMT_S, 0x27, 0x3, 0x00, 0xFF, 2, { RV_FO_FS2, RV_FO_MEM, 0, 0 }, 0xFF },

	/*
	 * F and D arithmetic with a rounding mode (OP-FP 1010011, funct7 and the format in its two low bits: 00 single, 01 double); the rounding mode is the written one or dynamic.
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "fadd.s", RV_FMT_R_RM, 0x53, 0x7, 0x00, 0xFF, 4, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, RV_FO_RM }, 0xFF },
	{ "fsub.s", RV_FMT_R_RM, 0x53, 0x7, 0x04, 0xFF, 4, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, RV_FO_RM }, 0xFF },
	{ "fmul.s", RV_FMT_R_RM, 0x53, 0x7, 0x08, 0xFF, 4, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, RV_FO_RM }, 0xFF },
	{ "fdiv.s", RV_FMT_R_RM, 0x53, 0x7, 0x0C, 0xFF, 4, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, RV_FO_RM }, 0xFF },
	{ "fadd.d", RV_FMT_R_RM, 0x53, 0x7, 0x01, 0xFF, 4, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, RV_FO_RM }, 0xFF },
	{ "fsub.d", RV_FMT_R_RM, 0x53, 0x7, 0x05, 0xFF, 4, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, RV_FO_RM }, 0xFF },
	{ "fmul.d", RV_FMT_R_RM, 0x53, 0x7, 0x09, 0xFF, 4, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, RV_FO_RM }, 0xFF },
	{ "fdiv.d", RV_FMT_R_RM, 0x53, 0x7, 0x0D, 0xFF, 4, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, RV_FO_RM }, 0xFF },
	{ "fsqrt.s", RV_FMT_R_UNARY, 0x53, 0x7, 0x2C, 0x00, 3, { RV_FO_FD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },
	{ "fsqrt.d", RV_FMT_R_UNARY, 0x53, 0x7, 0x2D, 0x00, 3, { RV_FO_FD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },

	/*
	 * Sign injection and comparison (funct3 selects the operation).
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "fsgnj.s", RV_FMT_R, 0x53, 0x0, 0x10, 0xFF, 3, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "fsgnjn.s", RV_FMT_R, 0x53, 0x1, 0x10, 0xFF, 3, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "fsgnjx.s", RV_FMT_R, 0x53, 0x2, 0x10, 0xFF, 3, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "fsgnj.d", RV_FMT_R, 0x53, 0x0, 0x11, 0xFF, 3, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "fsgnjn.d", RV_FMT_R, 0x53, 0x1, 0x11, 0xFF, 3, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "fsgnjx.d", RV_FMT_R, 0x53, 0x2, 0x11, 0xFF, 3, { RV_FO_FD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "feq.s", RV_FMT_R, 0x53, 0x2, 0x50, 0xFF, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "flt.s", RV_FMT_R, 0x53, 0x1, 0x50, 0xFF, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "fle.s", RV_FMT_R, 0x53, 0x0, 0x50, 0xFF, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "feq.d", RV_FMT_R, 0x53, 0x2, 0x51, 0xFF, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "flt.d", RV_FMT_R, 0x53, 0x1, 0x51, 0xFF, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },
	{ "fle.d", RV_FMT_R, 0x53, 0x0, 0x51, 0xFF, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_FS2, 0 }, 0xFF },

	/*
	 * Conversions between the two floating formats: narrowing takes a rounding mode, widening is exact and writes rm = 000.
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "fcvt.s.d", RV_FMT_R_UNARY, 0x53, 0x7, 0x20, 0x01, 3, { RV_FO_FD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.d.s", RV_FMT_R_UNARY, 0x53, 0x0, 0x21, 0x00, 2, { RV_FO_FD, RV_FO_FS1, 0, 0 }, 0x00 },

	/*
	 * Conversions from a floating register to an integer register (rs2 selects W, WU, L or LU).
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "fcvt.w.s", RV_FMT_R_UNARY, 0x53, 0x7, 0x60, 0x00, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.wu.s", RV_FMT_R_UNARY, 0x53, 0x7, 0x60, 0x01, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.l.s", RV_FMT_R_UNARY, 0x53, 0x7, 0x60, 0x02, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.lu.s", RV_FMT_R_UNARY, 0x53, 0x7, 0x60, 0x03, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.w.d", RV_FMT_R_UNARY, 0x53, 0x7, 0x61, 0x00, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.wu.d", RV_FMT_R_UNARY, 0x53, 0x7, 0x61, 0x01, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.l.d", RV_FMT_R_UNARY, 0x53, 0x7, 0x61, 0x02, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.lu.d", RV_FMT_R_UNARY, 0x53, 0x7, 0x61, 0x03, 3, { RV_FO_XD, RV_FO_FS1, RV_FO_RM, 0 }, 0xFF },

	/*
	 * Conversions from an integer register to a floating register; a 32-bit integer is exact in a double, so those two write rm = 000.
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "fcvt.s.w", RV_FMT_R_UNARY, 0x53, 0x7, 0x68, 0x00, 3, { RV_FO_FD, RV_FO_XS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.s.wu", RV_FMT_R_UNARY, 0x53, 0x7, 0x68, 0x01, 3, { RV_FO_FD, RV_FO_XS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.s.l", RV_FMT_R_UNARY, 0x53, 0x7, 0x68, 0x02, 3, { RV_FO_FD, RV_FO_XS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.s.lu", RV_FMT_R_UNARY, 0x53, 0x7, 0x68, 0x03, 3, { RV_FO_FD, RV_FO_XS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.d.w", RV_FMT_R_UNARY, 0x53, 0x0, 0x69, 0x00, 2, { RV_FO_FD, RV_FO_XS1, 0, 0 }, 0x00 },
	{ "fcvt.d.wu", RV_FMT_R_UNARY, 0x53, 0x0, 0x69, 0x01, 2, { RV_FO_FD, RV_FO_XS1, 0, 0 }, 0x00 },
	{ "fcvt.d.l", RV_FMT_R_UNARY, 0x53, 0x7, 0x69, 0x02, 3, { RV_FO_FD, RV_FO_XS1, RV_FO_RM, 0 }, 0xFF },
	{ "fcvt.d.lu", RV_FMT_R_UNARY, 0x53, 0x7, 0x69, 0x03, 3, { RV_FO_FD, RV_FO_XS1, RV_FO_RM, 0 }, 0xFF },

	/*
	 * Moves of the bits between the register files (funct3 000).
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "fmv.x.w", RV_FMT_R_UNARY, 0x53, 0x0, 0x70, 0x00, 2, { RV_FO_XD, RV_FO_FS1, 0, 0 }, 0x00 },
	{ "fmv.x.d", RV_FMT_R_UNARY, 0x53, 0x0, 0x71, 0x00, 2, { RV_FO_XD, RV_FO_FS1, 0, 0 }, 0x00 },
	{ "fmv.w.x", RV_FMT_R_UNARY, 0x53, 0x0, 0x78, 0x00, 2, { RV_FO_FD, RV_FO_XS1, 0, 0 }, 0x00 },
	{ "fmv.d.x", RV_FMT_R_UNARY, 0x53, 0x0, 0x79, 0x00, 2, { RV_FO_FD, RV_FO_XS1, 0, 0 }, 0x00 },

	/*
	 * The A extension (AMO opcode 0101111, funct5 in the field funct7 holds, funct3 the width): load-reserved, store-conditional and the read-modify-writes.
	 *
	 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the rows of the instructions named above.
	 */
	{ "lr.w", RV_FMT_AMO, 0x2F, 0x2, 0x02, 0xFF, 2, { RV_FO_XD, RV_FO_MEM0, 0, 0 }, 0xFF },
	{ "sc.w", RV_FMT_AMO, 0x2F, 0x2, 0x03, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "amoadd.w", RV_FMT_AMO, 0x2F, 0x2, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "amoswap.w", RV_FMT_AMO, 0x2F, 0x2, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "amoxor.w", RV_FMT_AMO, 0x2F, 0x2, 0x04, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "amoor.w", RV_FMT_AMO, 0x2F, 0x2, 0x08, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "amoand.w", RV_FMT_AMO, 0x2F, 0x2, 0x0C, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "lr.d", RV_FMT_AMO, 0x2F, 0x3, 0x02, 0xFF, 2, { RV_FO_XD, RV_FO_MEM0, 0, 0 }, 0xFF },
	{ "sc.d", RV_FMT_AMO, 0x2F, 0x3, 0x03, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "amoadd.d", RV_FMT_AMO, 0x2F, 0x3, 0x00, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "amoswap.d", RV_FMT_AMO, 0x2F, 0x3, 0x01, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "amoxor.d", RV_FMT_AMO, 0x2F, 0x3, 0x04, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "amoor.d", RV_FMT_AMO, 0x2F, 0x3, 0x08, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	{ "amoand.d", RV_FMT_AMO, 0x2F, 0x3, 0x0C, 0xFF, 3, { RV_FO_XD, RV_FO_XS2, RV_FO_MEM0, 0 }, 0xFF },
	/* The end of the table. */
	{ NULL, 0, 0, 0, 0, 0, 0, { 0, 0, 0, 0 }, 0 }
};

/*
 * The pseudo-instructions.  The operand shapes are those of a written
 * instruction; rv_expand_pseudo turns each into real instructions.
 *
 * Values referenced: none; the manual defines only real instructions.  The
 * expansion of each pseudo-instruction into them is listed in rv_expand_pseudo.
 */
static const struct rv_pseudo rv_pseudos[] = {
	{ "nop", RV_PS_NOP, 0, { 0, 0, 0 } },
	{ "mv", RV_PS_MV, 2, { RV_FO_XD, RV_FO_XS1, 0 } },
	{ "li", RV_PS_LI, 2, { RV_FO_XD, RV_FO_IMM12, 0 } },
	{ "la", RV_PS_LA, 2, { RV_FO_XD, RV_FO_IMM12, 0 } },
	{ "lla", RV_PS_LLA, 2, { RV_FO_XD, RV_FO_IMM12, 0 } },
	{ "neg", RV_PS_NEG, 2, { RV_FO_XD, RV_FO_XS1, 0 } },
	{ "not", RV_PS_NOT, 2, { RV_FO_XD, RV_FO_XS1, 0 } },
	{ "seqz", RV_PS_SEQZ, 2, { RV_FO_XD, RV_FO_XS1, 0 } },
	{ "snez", RV_PS_SNEZ, 2, { RV_FO_XD, RV_FO_XS1, 0 } },
	{ "sext.w", RV_PS_SEXTW, 2, { RV_FO_XD, RV_FO_XS1, 0 } },
	{ "j", RV_PS_J, 1, { RV_FO_JTARGET, 0, 0 } },
	{ "jal", RV_PS_JAL, 1, { RV_FO_JTARGET, 0, 0 } },
	{ "jalr", RV_PS_JALR, 1, { RV_FO_XS1, 0, 0 } },
	{ "jr", RV_PS_JR, 1, { RV_FO_XS1, 0, 0 } },
	{ "ret", RV_PS_RET, 0, { 0, 0, 0 } },
	{ "call", RV_PS_CALL, 1, { RV_FO_JTARGET, 0, 0 } },
	{ "tail", RV_PS_TAIL, 1, { RV_FO_JTARGET, 0, 0 } },
	{ "fence", RV_PS_FENCE, 0, { 0, 0, 0 } },
	{ "beqz", RV_PS_BEQZ, 2, { RV_FO_XS1, RV_FO_BTARGET, 0 } },
	{ "bnez", RV_PS_BNEZ, 2, { RV_FO_XS1, RV_FO_BTARGET, 0 } },
	{ "blez", RV_PS_BLEZ, 2, { RV_FO_XS1, RV_FO_BTARGET, 0 } },
	{ "bgez", RV_PS_BGEZ, 2, { RV_FO_XS1, RV_FO_BTARGET, 0 } },
	{ "bltz", RV_PS_BLTZ, 2, { RV_FO_XS1, RV_FO_BTARGET, 0 } },
	{ "bgtz", RV_PS_BGTZ, 2, { RV_FO_XS1, RV_FO_BTARGET, 0 } },
	{ "bgt", RV_PS_BGT, 3, { RV_FO_XS1, RV_FO_XS2, RV_FO_BTARGET } },
	{ "ble", RV_PS_BLE, 3, { RV_FO_XS1, RV_FO_XS2, RV_FO_BTARGET } },
	{ "bgtu", RV_PS_BGTU, 3, { RV_FO_XS1, RV_FO_XS2, RV_FO_BTARGET } },
	{ "bleu", RV_PS_BLEU, 3, { RV_FO_XS1, RV_FO_XS2, RV_FO_BTARGET } },
	{ "fmv.s", RV_PS_FMV_S, 2, { RV_FO_FD, RV_FO_FS1, 0 } },
	{ "fmv.d", RV_PS_FMV_D, 2, { RV_FO_FD, RV_FO_FS1, 0 } },
	{ "fneg.s", RV_PS_FNEG_S, 2, { RV_FO_FD, RV_FO_FS1, 0 } },
	{ "fneg.d", RV_PS_FNEG_D, 2, { RV_FO_FD, RV_FO_FS1, 0 } },
	{ "fabs.s", RV_PS_FABS_S, 2, { RV_FO_FD, RV_FO_FS1, 0 } },
	{ "fabs.d", RV_PS_FABS_D, 2, { RV_FO_FD, RV_FO_FS1, 0 } },
	{ "csrr", RV_PS_CSRR, 2, { RV_FO_XD, RV_FO_CSR, 0 } },
	{ "csrw", RV_PS_CSRW, 2, { RV_FO_CSR, RV_FO_XS1, 0 } },
	{ "csrs", RV_PS_CSRS, 2, { RV_FO_CSR, RV_FO_XS1, 0 } },
	{ "csrc", RV_PS_CSRC, 2, { RV_FO_CSR, RV_FO_XS1, 0 } },
	{ "csrwi", RV_PS_CSRWI, 2, { RV_FO_CSR, RV_FO_UIMM5, 0 } },
	{ "csrsi", RV_PS_CSRSI, 2, { RV_FO_CSR, RV_FO_UIMM5, 0 } },
	{ "csrci", RV_PS_CSRCI, 2, { RV_FO_CSR, RV_FO_UIMM5, 0 } },
	{ "rdtime", RV_PS_RDTIME, 1, { RV_FO_XD, 0, 0 } },
	{ "rdcycle", RV_PS_RDCYCLE, 1, { RV_FO_XD, 0, 0 } },
	{ "rdinstret", RV_PS_RDINSTRET, 1, { RV_FO_XD, 0, 0 } },
	{ "frcsr", RV_PS_FRCSR, 1, { RV_FO_XD, 0, 0 } },
	{ "fscsr", RV_PS_FSCSR, 1, { RV_FO_XS1, 0, 0 } },
	{ "fscsr", RV_PS_FSCSR, 2, { RV_FO_XD, RV_FO_XS1, 0 } },

	/* The end of the table. */
	{ NULL, 0, 0, { 0, 0, 0 } }
};

/*
 * The register names the parser accepts, in any order; lookup is a scan.
 *
 * Values referenced: [RVPSABI] "Register Convention" (ABI names of the
 * integer and floating registers; fp is the second name of s0) and [RVISA]
 * (the numbered names x0..x31 and f0..f31).
 */
static const struct rv_register_name rv_register_names[] = {
	/* The numbered names of the integer registers. */
	{ "x0", RV_X0 },
	{ "x1", RV_X1 },
	{ "x2", RV_X2 },
	{ "x3", RV_X3 },
	{ "x4", RV_X4 },
	{ "x5", RV_X5 },
	{ "x6", RV_X6 },
	{ "x7", RV_X7 },
	{ "x8", RV_X8 },
	{ "x9", RV_X9 },
	{ "x10", RV_X10 },
	{ "x11", RV_X11 },
	{ "x12", RV_X12 },
	{ "x13", RV_X13 },
	{ "x14", RV_X14 },
	{ "x15", RV_X15 },
	{ "x16", RV_X16 },
	{ "x17", RV_X17 },
	{ "x18", RV_X18 },
	{ "x19", RV_X19 },
	{ "x20", RV_X20 },
	{ "x21", RV_X21 },
	{ "x22", RV_X22 },
	{ "x23", RV_X23 },
	{ "x24", RV_X24 },
	{ "x25", RV_X25 },
	{ "x26", RV_X26 },
	{ "x27", RV_X27 },
	{ "x28", RV_X28 },
	{ "x29", RV_X29 },
	{ "x30", RV_X30 },
	{ "x31", RV_X31 },
	/* The numbered names of the floating registers. */
	{ "f0", RV_F0 },
	{ "f1", RV_F1 },
	{ "f2", RV_F2 },
	{ "f3", RV_F3 },
	{ "f4", RV_F4 },
	{ "f5", RV_F5 },
	{ "f6", RV_F6 },
	{ "f7", RV_F7 },
	{ "f8", RV_F8 },
	{ "f9", RV_F9 },
	{ "f10", RV_F10 },
	{ "f11", RV_F11 },
	{ "f12", RV_F12 },
	{ "f13", RV_F13 },
	{ "f14", RV_F14 },
	{ "f15", RV_F15 },
	{ "f16", RV_F16 },
	{ "f17", RV_F17 },
	{ "f18", RV_F18 },
	{ "f19", RV_F19 },
	{ "f20", RV_F20 },
	{ "f21", RV_F21 },
	{ "f22", RV_F22 },
	{ "f23", RV_F23 },
	{ "f24", RV_F24 },
	{ "f25", RV_F25 },
	{ "f26", RV_F26 },
	{ "f27", RV_F27 },
	{ "f28", RV_F28 },
	{ "f29", RV_F29 },
	{ "f30", RV_F30 },
	{ "f31", RV_F31 },
	/* The ABI names of the integer registers, and fp, the second name of s0. */
	{ "zero", RV_X0 },
	{ "ra", RV_X1 },
	{ "sp", RV_X2 },
	{ "gp", RV_X3 },
	{ "tp", RV_X4 },
	{ "t0", RV_X5 },
	{ "t1", RV_X6 },
	{ "t2", RV_X7 },
	{ "s0", RV_X8 },
	{ "s1", RV_X9 },
	{ "a0", RV_X10 },
	{ "a1", RV_X11 },
	{ "a2", RV_X12 },
	{ "a3", RV_X13 },
	{ "a4", RV_X14 },
	{ "a5", RV_X15 },
	{ "a6", RV_X16 },
	{ "a7", RV_X17 },
	{ "s2", RV_X18 },
	{ "s3", RV_X19 },
	{ "s4", RV_X20 },
	{ "s5", RV_X21 },
	{ "s6", RV_X22 },
	{ "s7", RV_X23 },
	{ "s8", RV_X24 },
	{ "s9", RV_X25 },
	{ "s10", RV_X26 },
	{ "s11", RV_X27 },
	{ "t3", RV_X28 },
	{ "t4", RV_X29 },
	{ "t5", RV_X30 },
	{ "t6", RV_X31 },
	{ "fp", RV_X8 },
	/* The ABI names of the floating registers. */
	{ "ft0", RV_F0 },
	{ "ft1", RV_F1 },
	{ "ft2", RV_F2 },
	{ "ft3", RV_F3 },
	{ "ft4", RV_F4 },
	{ "ft5", RV_F5 },
	{ "ft6", RV_F6 },
	{ "ft7", RV_F7 },
	{ "fs0", RV_F8 },
	{ "fs1", RV_F9 },
	{ "fa0", RV_F10 },
	{ "fa1", RV_F11 },
	{ "fa2", RV_F12 },
	{ "fa3", RV_F13 },
	{ "fa4", RV_F14 },
	{ "fa5", RV_F15 },
	{ "fa6", RV_F16 },
	{ "fa7", RV_F17 },
	{ "fs2", RV_F18 },
	{ "fs3", RV_F19 },
	{ "fs4", RV_F20 },
	{ "fs5", RV_F21 },
	{ "fs6", RV_F22 },
	{ "fs7", RV_F23 },
	{ "fs8", RV_F24 },
	{ "fs9", RV_F25 },
	{ "fs10", RV_F26 },
	{ "fs11", RV_F27 },
	{ "ft8", RV_F28 },
	{ "ft9", RV_F29 },
	{ "ft10", RV_F30 },
	{ "ft11", RV_F31 },
	/* The end of the table. */
	{ NULL, CG_REG_NONE }
};

/*
 * The names of the modifiers written %name(expression), and their numbers.
 *
 * Values referenced: [RVPSABI] "Relocations": the assembly notation of each
 * relocation (hi, lo, pcrel_hi, pcrel_lo, got_pcrel_hi, tls_ie_pcrel_hi,
 * tls_gd_pcrel_hi, tprel_hi, tprel_lo, tprel_add).
 */
static const struct rv_name_number rv_modifier_names[] = {
	{ "got_pcrel_hi", RV_MOD_GOT_PCREL_HI },
	{ "tls_ie_pcrel_hi", RV_MOD_TLS_IE_PCREL_HI },
	{ "tls_gd_pcrel_hi", RV_MOD_TLS_GD_PCREL_HI },
	{ "pcrel_hi", RV_MOD_PCREL_HI },
	{ "pcrel_lo", RV_MOD_PCREL_LO },
	{ "hi", RV_MOD_HI },
	{ "lo", RV_MOD_LO },
	{ "tprel_hi", RV_MOD_TPREL_HI },
	{ "tprel_lo", RV_MOD_TPREL_LO },
	{ "tprel_add", RV_MOD_TPREL_ADD },
	{ NULL, 0 }
};

/*
 * The names of the rounding modes and the rm field value of each.
 *
 * Values referenced: [RVISA] "Rounding Modes" (rm encodings RNE 000, RTZ 001, RDN 010, RUP 011, RMM 100, DYN 111).
 */
static const struct rv_name_number rv_round_names[] = {
	{ "rne", RV_RM_RNE },
	{ "rtz", RV_RM_RTZ },
	{ "rdn", RV_RM_RDN },
	{ "rup", RV_RM_RUP },
	{ "rmm", RV_RM_RMM },
	{ "dyn", RV_RM_DYN },
	{ NULL, 0 }
};

/*
 * The names of the CSRs the assembler knows and their numbers: the floating-point CSRs, the entropy source, the
 * counters a user program may read and the supervisor CSRs.  Any other CSR is written as its number.
 *
 * Values referenced: [RVISA] chapters "F" (fflags 0x001, frm 0x002, fcsr 0x003), "Zkr" (seed 0x015) and "Zicntr"
 * (cycle 0xC00, time 0xC01, instret 0xC02); the RISC-V privileged architecture manual, the CSR address table
 * (sstatus 0x100, sie 0x104, stvec 0x105, scounteren 0x106, senvcfg 0x10A, sscratch 0x140, sepc 0x141,
 * scause 0x142, stval 0x143, sip 0x144, stimecmp 0x14D, satp 0x180).
 */
static const struct rv_name_number rv_csr_names[] = {
	{ "fflags", 0x001U },
	{ "frm", 0x002U },
	{ "fcsr", 0x003U },
	{ "seed", 0x015U },
	{ "sstatus", 0x100U },
	{ "sie", 0x104U },
	{ "stvec", 0x105U },
	{ "scounteren", 0x106U },
	{ "senvcfg", 0x10AU },
	{ "sscratch", 0x140U },
	{ "sepc", 0x141U },
	{ "scause", 0x142U },
	{ "stval", 0x143U },
	{ "sip", 0x144U },
	{ "stimecmp", 0x14DU },
	{ "satp", 0x180U },
	{ "cycle", 0xC00U },
	{ "time", 0xC01U },
	{ "instret", 0xC02U },
	{ NULL, 0 }
};

/*
 * The assembler part of riscv64.
 */
const struct as_target_ops rv_as_target_ops = {
	&zc_target_riscv64,
	"#",
	rv_as_instruction,
	rv_as_apply_fixup,
	rv_as_modifier,
	rv_as_directive,
	rv_as_data_reloc,
	rv_as_fill_code,
	0,
	rv_as_fill_code_at,
	rv_as_is_tls_reloc
};

/* Tells whether a riscv64 relocation type requires its target symbol to have type STT_TLS. */
static int
rv_as_is_tls_reloc(
	uint32_t type)
{
	/* TPREL_HI20/LO12_I/LO12_S/ADD, TLS_GOT/TLS_GD, and TLS data relocations. */
	switch (type) {
	case ZC_R_RISCV_TLS_DTPMOD32:
	case ZC_R_RISCV_TLS_DTPMOD64:
	case ZC_R_RISCV_TLS_DTPREL32:
	case ZC_R_RISCV_TLS_DTPREL64:
	case ZC_R_RISCV_TLS_TPREL32:
	case ZC_R_RISCV_TLS_TPREL64:
	case ZC_R_RISCV_TLS_GOT_HI20:
	case ZC_R_RISCV_TLS_GD_HI20:
	case ZC_R_RISCV_TPREL_HI20:
	case ZC_R_RISCV_TPREL_LO12_I:
	case ZC_R_RISCV_TPREL_LO12_S:
	case ZC_R_RISCV_TPREL_ADD:
		return 1;
	default:
		return 0;
	}
}

static const struct rv_form *rv_find_form(const char *mnemonic, unsigned *aq, unsigned *rl);
static const struct rv_pseudo *rv_find_pseudo(const char *mnemonic);
static int rv_operand_matches(const struct rv_asm_operand *operand, unsigned form_operand);
static unsigned rv_hw_number(cg_reg reg);
static uint32_t rv_pack_i(unsigned opcode, unsigned funct3, unsigned rd, unsigned rs1, int64_t imm);
static uint32_t rv_pack_s(unsigned opcode, unsigned funct3, unsigned rs1, unsigned rs2, int64_t imm);
static uint32_t rv_pack_b(unsigned funct3, unsigned rs1, unsigned rs2, int64_t imm);
static uint32_t rv_pack_u(unsigned opcode, unsigned rd, int64_t imm20);
static uint32_t rv_pack_j(unsigned rd, int64_t imm);
static int rv_encode_real(const struct rv_form *form, const struct rv_asm_inst *inst, unsigned aq, unsigned rl, struct rv_encoded *out, const char **message);
static int rv_expand_pseudo(const struct rv_pseudo *pseudo, const struct rv_asm_inst *inst, struct rv_encoded *out, const char **message);
static int rv_parse_modifier(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *expr);
static int64_t rv_shift_down12(int64_t value);
static int64_t rv_low12(int64_t value);
static unsigned rv_constant_build(int64_t value, struct rv_const_step steps[8], unsigned count);
static const struct rv_register_name *rv_register_lookup(const char *text, size_t length);
static int rv_operands_fit(const struct rv_asm_inst *inst, unsigned count, const unsigned char *operands);
static int rv_resolve_immediate(const struct as_expr *expr, unsigned placement, int64_t *value, uint32_t *reloc_type, const char **message);
static int rv_add_fixup(struct rv_encoded *out, unsigned offset, unsigned size, uint32_t reloc_type, const struct as_expr *expr, const char **message);
static int rv_reloc_is_pc_relative(uint32_t reloc_type);
static int rv_reloc_keeps_symbol(uint32_t reloc_type);
static int rv_collect_operands(const struct rv_form *form, const struct rv_asm_inst *inst, struct rv_fields *fields);
static int rv_build_word(const struct rv_form *form, const struct rv_fields *fields, unsigned aq, unsigned rl, struct rv_encoded *out, const char **message);
static int rv_build_register_word(const struct rv_form *form, const struct rv_fields *fields, unsigned aq, unsigned rl, uint32_t *word, uint32_t *reloc_type, const char **message);
static int rv_build_immediate_word(const struct rv_form *form, const struct rv_fields *fields, uint32_t *word, uint32_t *reloc_type, const char **message);
static int rv_shamt_value(const struct as_expr *expr, int64_t limit, int64_t *value, const char **message);
static int rv_csr_value(const struct as_expr *expr, int64_t *value, const char **message);
static int rv_uimm5_value(const struct as_expr *expr, int64_t *value, const char **message);
static struct rv_asm_operand rv_make_register(cg_reg reg);
static struct rv_asm_operand rv_make_immediate(int64_t value);
static struct rv_asm_operand rv_make_memory(cg_reg base);
static struct rv_asm_operand rv_make_fence_set(unsigned value);
static int rv_encode_template(const struct rv_asm_inst *inst, const char *mnemonic, unsigned count, const struct rv_asm_operand *operands, struct rv_encoded *out, const char **message);
static int rv_expand_call(const struct rv_pseudo *pseudo, const struct rv_asm_inst *inst, struct rv_encoded *out, const char **message);
static int rv_expand_address(const struct rv_pseudo *pseudo, const struct rv_asm_inst *inst, struct rv_encoded *out, const char **message);
static int rv_expand_constant(const struct rv_asm_inst *inst, struct rv_encoded *out, const char **message);
static int rv_parse_operand_names(struct as_ctx *ctx, struct as_lexer *lex, struct rv_asm_operand *operand, unsigned names);
static int rv_parse_base_suffix(struct as_ctx *ctx, struct as_lexer *lex, struct rv_asm_operand *operand);
static int rv_parse_bare_memory(struct as_lexer *lex, struct rv_asm_operand *operand);
static int rv_fence_set_value(const char *text, size_t length, unsigned *value);
static unsigned rv_names_for_mnemonic(const char *mnemonic);
static int rv_is_target_mnemonic(const char *mnemonic);
static void rv_append_decimal(char *buffer, size_t *length, uint64_t value);
static void rv_replace_bits(unsigned char *place, uint32_t keep_mask, uint32_t bits);
static int rv_patch_call(struct as_ctx *ctx, unsigned char *place, int64_t value);
static int rv_patch_data(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
static int rv_patch_field(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
static int rv_directive_option(struct as_ctx *ctx, struct as_lexer *lex);
static int rv_arch_item_adds_c(const char *text, size_t length, int sign);
static int rv_extension_at(const char *text, size_t length, size_t position);

/*
 * Splits value into the steps that build it in a register: returns 1..8.
 *
 * A value that fits 12 bits is one addi from the zero register.  One that
 * fits 32 bits is lui of its upper part, rounded so that the lower 12 bits
 * can be added as a signed number, and addiw (not addi) of the lower part,
 * which keeps the result right where lui sign-extends past bit 31.  Any
 * other value is built as a smaller value shifted up with the zero bits it
 * ends in, plus its lower 12 bits.
 *
 * Values referenced: [RVISA] RV32I "Integer Register-Immediate Instructions"
 * (lui puts its 20-bit immediate in bits 31:12, and RV64 sign-extends the
 * 32-bit result) and RV64I addiw.
 */
unsigned
rv_constant_steps(
	int64_t value,
	struct rv_const_step steps[8])
{
	unsigned count;

	/* Builds the value from the first step on. */
	count = rv_constant_build(value, steps, 0);

	/* Succeeded: the steps are in the array. */
	return count;
}

/*
 * Encodes one real instruction or pseudo-instruction: 0 with the words and fixups, or -1 with message set.
 *
 * A real instruction is tried first; a mnemonic that is a pseudo-instruction too (jal, jalr and fence
 * with their shorter operand lists) falls through to the pseudo-instructions when no real form fits.
 */
int
rv_encode(
	const struct rv_asm_inst *inst,
	struct rv_encoded *out,
	const char **message)
{
	const struct rv_form *first;
	const struct rv_form *form;
	const struct rv_pseudo *first_pseudo;
	const struct rv_pseudo *pseudo;
	unsigned aq;
	unsigned rl;
	int different;
	int fits;
	int status;

	/* Starts from nothing encoded. */
	memset(out, 0, sizeof(*out));
	*message = NULL;
	aq = 0;
	rl = 0;

	/* The compressed instructions are a separate extension that this assembler never produces. */
	if (inst->mnemonic[0] == 'c' && inst->mnemonic[1] == '.') {
		*message = "compressed instructions are not supported";
		return -1;
	}

	/* Tries each real form of the mnemonic whose operands fit. */
	first = rv_find_form(inst->mnemonic, &aq, &rl);
	form = first;
	while (form != NULL && form->mnemonic != NULL) {
		different = strcmp(form->mnemonic, first->mnemonic);
		if (different != 0)
			break;
		fits = rv_operands_fit(inst, form->operand_count, form->operands);
		if (fits) {
			status = rv_encode_real(form, inst, aq, rl, out, message);
			if (status != 0)
				return -1;

			/* Succeeded: one real instruction. */
			return 0;
		}
		form++;
	}

	/* Tries each pseudo-instruction of the mnemonic whose operands fit. */
	first_pseudo = rv_find_pseudo(inst->mnemonic);
	pseudo = first_pseudo;
	while (pseudo != NULL && pseudo->mnemonic != NULL) {
		different = strcmp(pseudo->mnemonic, first_pseudo->mnemonic);
		if (different != 0)
			break;
		fits = rv_operands_fit(inst, pseudo->operand_count, pseudo->operands);
		if (fits) {
			status = rv_expand_pseudo(pseudo, inst, out, message);
			if (status != 0)
				return -1;

			/* Succeeded: the pseudo-instruction is expanded. */
			return 0;
		}
		pseudo++;
	}

	/* A known mnemonic with the wrong operands, or no such mnemonic. */
	if (first != NULL || first_pseudo != NULL) {
		*message = "invalid operands";
		return -1;
	}
	*message = "unknown instruction";
	return -1;
}

/*
 * Parses one operand (register, immediate with %modifier, offset(base), target, rounding mode, fence set): 0, or -1 after a diagnostic.
 *
 * All the special names are read as such here; the assembler reads the rounding modes only after a
 * floating mnemonic and the fence sets only after a fence.
 */
int
rv_parse_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct rv_asm_operand *operand)
{
	int status;

	/* Reads the operand with every kind of special name allowed. */
	status = rv_parse_operand_names(ctx, lex, operand, RV_NAMES_ROUND | RV_NAMES_FENCE);
	if (status != 0)
		return -1;

	/* Succeeded: the operand is parsed. */
	return 0;
}

/*
 * Parses, encodes and emits one instruction line.
 *
 * The auipc of la and lla gets a label of its own, named from its section and offset, because the %pcrel_lo
 * of the instruction after it must name the auipc.  The label is a local symbol that the relocation keeps.
 */
static int
rv_as_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	struct rv_asm_inst inst;
	struct rv_encoded encoded;
	struct as_fixup fixup;
	const struct zc_obj_section *section;
	unsigned char bytes[32];
	char label_name[64];
	const char *message;
	size_t label_length;
	uint64_t start;
	uint32_t label;
	unsigned names;
	unsigned index;
	unsigned byte_length;
	unsigned text_flags;
	uint16_t half;
	int compress_here;
	int needs_label;
	int at_end;
	int accepted;
	int status;

	/* Starts from an instruction with no operands. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = mnemonic;
	inst.loc = *as_location(ctx);
	names = rv_names_for_mnemonic(mnemonic);
	if (strcmp(mnemonic, "call") == 0 || strcmp(mnemonic, "tail") == 0)
		names |= RV_NAMES_SYMBOL;

	/* Reads the operands, separated by commas. */
	at_end = as_lex_at_end(lex);
	while (!at_end) {
		if (inst.operand_count == 4) {
			zc_error(as_diag(ctx), as_location(ctx), "too many operands for '%s'", mnemonic);
			return -1;
		}
		status = rv_parse_operand_names(ctx, lex, &inst.op[inst.operand_count], names);
		if (status != 0)
			return -1;
		inst.operand_count++;
		accepted = as_lex_accept(lex, ',');
		if (!accepted)
			break;
	}

	/* A branch, jump or call target that is a plain number has nothing to be relative to in an object file. */
	if (inst.operand_count != 0 && rv_is_target_mnemonic(mnemonic)) {
		index = inst.operand_count - 1;
		if (inst.op[index].kind == RV_OPD_IMM && inst.op[index].expr.modifier == 0 && inst.op[index].expr.is_constant) {
			zc_error(as_diag(ctx), as_location(ctx), "the target of '%s' must be a symbol", mnemonic);
			return -1;
		}
	}

	/* Encodes the instruction. */
	status = rv_encode(&inst, &encoded, &message);
	if (status != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "%s: '%s'", message, mnemonic);
		return -1;
	}

	/* Finds out whether an address pair left a pcrel_lo that must name its auipc. */
	needs_label = 0;
	for (index = 0;
	     index < encoded.fixup_count;
	     index++) {
		if ((encoded.fixups[index].reloc_type == ZC_R_RISCV_PCREL_LO12_I || encoded.fixups[index].reloc_type == ZC_R_RISCV_PCREL_LO12_S) &&
		    encoded.fixups[index].expr.symbol == 0)
			needs_label = 1;
	}

	/* Defines the label of the auipc at the place the pair starts. */
	start = as_offset(ctx);
	label = 0;
	if (needs_label) {
		label_length = 0;
		memcpy(label_name, ".Lrv.la.", 8);
		label_length = 8;
		rv_append_decimal(label_name, &label_length, as_current_section(ctx));
		label_name[label_length] = '.';
		label_length++;
		rv_append_decimal(label_name, &label_length, start);
		label_name[label_length] = '\0';
		label = as_symbol_lookup(ctx, label_name, label_length);
		status = as_symbol_define_here(ctx, label);
		if (status != 0) {
			zc_error(as_diag(ctx), as_location(ctx), "the label of '%s' is defined twice", mnemonic);
			return -1;
		}
	}

	/* Appends the words to the current section, compressing eligible fixed words when active. */
	text_flags = as_text_flags(ctx);
	section = zc_obj_section_at(ctx->obj, as_current_section(ctx));
	compress_here = 0;
	if ((text_flags & AS_TEXT_COMPRESS) != 0 &&
	    (text_flags & AS_TEXT_NO_COMPRESSED) == 0 &&
	    (section->flags & ZC_SHF_EXECINSTR) != 0 &&
	    as_get_state(ctx, RV_STATE_NORVC) == 0 &&
	    encoded.fixup_count == 0)
		compress_here = 1;

	byte_length = 0;
	for (index = 0;
	     index < encoded.word_count;
	     index++) {
		if (compress_here != 0 && rv_compress(encoded.words[index], &half) != 0) {
			zc_put_le(bytes + byte_length, (uint64_t)half, 2);
			byte_length += 2;
			ctx->obj->elf_flags |= ZC_EF_RISCV_RVC;
		} else {
			zc_put_le(bytes + byte_length, encoded.words[index], 4);
			byte_length += 4;
		}
	}
	as_emit_bytes(ctx, bytes, byte_length);

	/* Registers each field that holds a symbol. */
	for (index = 0;
	     index < encoded.fixup_count;
	     index++) {
		memset(&fixup, 0, sizeof(fixup));
		fixup.offset = start + encoded.fixups[index].offset;
		fixup.reloc_type = encoded.fixups[index].reloc_type;
		fixup.expr = encoded.fixups[index].expr;
		fixup.pc_relative = encoded.fixups[index].pc_relative;
		fixup.size = encoded.fixups[index].size;
		if (encoded.fixups[index].keep_symbol)
			fixup.flags = AS_FIXUP_KEEP_SYMBOL;

		/* The pcrel_lo of an address pair names the label of the auipc. */
		if ((fixup.reloc_type == ZC_R_RISCV_PCREL_LO12_I || fixup.reloc_type == ZC_R_RISCV_PCREL_LO12_S) && fixup.expr.symbol == 0)
			fixup.expr.symbol = label;
		as_add_fixup(ctx, &fixup);
	}

	/* Succeeded: the instruction is in the section. */
	return 0;
}

/*
 * Patches a fixup resolved inside the object; the relocations of the linker are never reached here.
 *
 * What reaches this function is the fixups that closed in the object (the branch, the jump and the call pair,
 * whose value is the distance from the instruction) and the fixups whose value became a constant (the data
 * words, and %hi and %lo of a symbol that is a constant).  A relocation that the linker computes from an
 * address it alone knows (pcrel, got, tls) cannot be given a constant, so one that arrives is a mistake of
 * the source.
 *
 * Values referenced: [RVPSABI] "Relocations" for each type: BRANCH, JAL and CALL_PLT are the distance S + A - P,
 * HI20 and LO12 the upper and lower parts of S + A, 32 and 64 the address as it is, 32_PCREL the distance.
 */
static int
rv_as_apply_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	int status;

	/* A pair of instructions has its own writer. */
	if (fixup->reloc_type == ZC_R_RISCV_CALL_PLT) {
		if (fixup->size != 8) {
			zc_error(as_diag(ctx), as_location(ctx), "relocation type %u does not fit a field of %u bytes", (unsigned)fixup->reloc_type, fixup->size);
			return -1;
		}
		status = rv_patch_call(ctx, place, value);
		if (status != 0)
			return -1;

		/* Succeeded: both words of the call are written. */
		return 0;
	}

	/* The data words. */
	if (fixup->reloc_type == ZC_R_RISCV_32 || fixup->reloc_type == ZC_R_RISCV_64 || fixup->reloc_type == ZC_R_RISCV_32_PCREL) {
		status = rv_patch_data(ctx, fixup, place, value);
		if (status != 0)
			return -1;

		/* Succeeded: the data field is written. */
		return 0;
	}

	/* The fields of one instruction. */
	status = rv_patch_field(ctx, fixup, place, value);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction field is written. */
	return 0;
}

/*
 * Maps the suffix of an @name to its number, 0 when unknown.
 */
static unsigned
rv_as_modifier(
	const char *name)
{
	int different;

	/* The one suffix of riscv64: a call through the procedure linkage table. */
	different = strcmp(name, "plt");
	if (different == 0)
		return RV_MOD_PLT;

	/* The target has no other @ modifier. */
	return 0;
}

/*
 * Handles .option, .attribute, .half and .dword; 0 for others.
 *
 * Neither relaxation nor compression is ever done, so the options are accepted and ignored (when the
 * architecture has no compressed instructions, an option that turns them on is refused), and the
 * attributes (a section the linker does not read) are accepted and dropped.
 */
static int
rv_as_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	struct as_token token;
	int different;
	int status;

	/* The options. */
	different = strcmp(name, "option");
	if (different == 0) {
		status = rv_directive_option(ctx, lex);
		if (status != 0)
			return -1;

		/* Succeeded: the option is accepted. */
		return 1;
	}

	/* The attributes: the rest of the statement is read and dropped. */
	different = strcmp(name, "attribute");
	if (different == 0) {
		for (;;) {
			status = as_lex_next(lex, &token);
			if (status != 0)
				return -1;
			if (token.kind == AS_TOK_END)
				break;
		}

		/* Succeeded: the attribute is dropped. */
		return 1;
	}

	/* The data directives spelled the riscv64 way: .half is .short and .dword is .quad. */
	different = strcmp(name, "half");
	if (different == 0)
		return as_directive(ctx, "short", lex);
	different = strcmp(name, "dword");
	if (different == 0)
		return as_directive(ctx, "quad", lex);

	/* Any other directive is the core's. */
	return 0;
}

/*
 * Returns the relocation of a data directive of size bytes, 0 when none exists.
 *
 * Values referenced: [RVPSABI] "Relocations": R_RISCV_32 (1), R_RISCV_64 (2), R_RISCV_32_PCREL (57).
 */
static uint32_t
rv_as_data_reloc(
	unsigned size,
	int pc_relative,
	unsigned modifier)
{
	/* A modifier has no meaning in a data word. */
	if (modifier != 0)
		return 0;

	/* The one PC-relative data value. */
	if (pc_relative) {
		if (size == 4)
			return ZC_R_RISCV_32_PCREL;
		return 0;
	}

	/* An absolute data value. */
	if (size == 4)
		return ZC_R_RISCV_32;
	if (size == 8)
		return ZC_R_RISCV_64;

	/* A byte or a halfword has no relocation. */
	return 0;
}

/*
 * Fills code padding with nop words.
 *
 * Values referenced: [RVISA] RV32I "HINT Instructions"/nop: addi x0, x0, 0, the word 0x00000013.
 */
static int
rv_as_fill_code(
	unsigned char *out,
	size_t size)
{
	size_t offset;

	/* An instruction is four bytes, so only a multiple of four can be filled. */
	if ((size & 3) != 0)
		return -1;

	/* Writes one nop word after another. */
	for (offset = 0;
	     offset < size;
	     offset += 4)
		zc_put_le(out + offset, RV_NOP_WORD, 4);

	/* Succeeded: the padding is nops. */
	return 0;
}

/*
 * Fills code padding in context: emits a leading c.nop when two extra bytes
 * remain and compression is active, otherwise falls back to four-byte nops.
 */
static int
rv_as_fill_code_at(
	struct as_ctx *ctx,
	unsigned char *out,
	size_t size)
{
	unsigned text_flags;
	size_t offset;

	/* Odd padding lengths cannot be filled with riscv64 instructions. */
	if ((size & 1) != 0)
		return -1;

	/* A multiple of four is filled with four-byte nop words. */
	if ((size & 3) == 0)
		return rv_as_fill_code(out, size);

	/* A two-byte remainder requires compression to be active and allowed by the architecture. */
	text_flags = as_text_flags(ctx);
	if ((text_flags & AS_TEXT_COMPRESS) == 0 || (text_flags & AS_TEXT_NO_COMPRESSED) != 0)
		return -1;

	/* Writes the two-byte c.nop first so the remaining words sit on a four-byte boundary. */
	zc_put_le(out, RV_CNOP_HALF, 2);
	ctx->obj->elf_flags |= ZC_EF_RISCV_RVC;
	for (offset = 2;
	     offset < size;
	     offset += 4)
		zc_put_le(out + offset, RV_NOP_WORD, 4);

	/* Succeeded: the padding begins with c.nop followed by nop words. */
	return 0;
}

/*
 * Finds the first real form of a mnemonic, splitting the .aq, .rl and .aqrl suffix off an atomic one.
 */
static const struct rv_form *
rv_find_form(
	const char *mnemonic,
	unsigned *aq,
	unsigned *rl)
{
	char name[RV_NAME_MAX];
	size_t length;
	size_t suffix;
	unsigned index;
	int different;

	/* A name too long to be a mnemonic is none. */
	length = strlen(mnemonic);
	if (length >= RV_NAME_MAX)
		return NULL;

	/* A mnemonic written exactly as the table spells it. */
	*aq = 0;
	*rl = 0;
	for (index = 0;
	     rv_forms[index].mnemonic != NULL;
	     index++) {
		different = strcmp(mnemonic, rv_forms[index].mnemonic);
		if (different == 0)
			return &rv_forms[index];
	}

	/* An atomic instruction with the ordering bits spelled as a suffix. */
	memcpy(name, mnemonic, length + 1);
	suffix = 0;
	different = 1;
	if (length > 5)
		different = strcmp(name + length - 5, ".aqrl");
	if (different == 0) {
		suffix = 5;
		*aq = 1;
		*rl = 1;
	}
	if (suffix == 0 && length > 3) {
		different = strcmp(name + length - 3, ".aq");
		if (different == 0) {
			suffix = 3;
			*aq = 1;
		}
	}
	if (suffix == 0 && length > 3) {
		different = strcmp(name + length - 3, ".rl");
		if (different == 0) {
			suffix = 3;
			*rl = 1;
		}
	}

	/* Nothing to strip. */
	if (suffix == 0)
		return NULL;

	/* Only an atomic instruction takes the ordering bits. */
	name[length - suffix] = '\0';
	for (index = 0;
	     rv_forms[index].mnemonic != NULL;
	     index++) {
		different = strcmp(name, rv_forms[index].mnemonic);
		if (different == 0 && rv_forms[index].format == RV_FMT_AMO)
			return &rv_forms[index];
	}

	/* The suffix means nothing on this mnemonic. */
	*aq = 0;
	*rl = 0;
	return NULL;
}

/*
 * Finds the first pseudo-instruction of a mnemonic.
 */
static const struct rv_pseudo *
rv_find_pseudo(
	const char *mnemonic)
{
	unsigned index;
	int different;

	/* Scans the table for the first row of the mnemonic. */
	for (index = 0;
	     rv_pseudos[index].mnemonic != NULL;
	     index++) {
		different = strcmp(mnemonic, rv_pseudos[index].mnemonic);
		if (different == 0)
			return &rv_pseudos[index];
	}

	/* No such pseudo-instruction. */
	return NULL;
}

/*
 * Tells whether a parsed operand fits a form's operand position.
 */
static int
rv_operand_matches(
	const struct rv_asm_operand *operand,
	unsigned form_operand)
{
	/* Decides by the position's kind of operand. */
	switch (form_operand) {
	case RV_FO_XD:
	case RV_FO_XS1:
	case RV_FO_XS2:
		if (operand->kind != RV_OPD_XREG)
			return 0;
		if (operand->reg < RV_X0 || operand->reg > RV_X31)
			return 0;
		return 1;

	case RV_FO_FD:
	case RV_FO_FS1:
	case RV_FO_FS2:
		if (operand->kind != RV_OPD_FREG)
			return 0;
		if (operand->reg < RV_F0 || operand->reg > RV_F31)
			return 0;
		return 1;

	case RV_FO_IMM12:
	case RV_FO_IMM20:
	case RV_FO_SHAMT6:
	case RV_FO_SHAMT5:
	case RV_FO_CSR:
	case RV_FO_UIMM5:
		if (operand->kind != RV_OPD_IMM)
			return 0;
		return 1;

	case RV_FO_MEM:
		if (operand->kind != RV_OPD_MEM)
			return 0;
		if (operand->reg < RV_X0 || operand->reg > RV_X31)
			return 0;
		return 1;

	case RV_FO_MEM0:
		/* A base register alone: any offset is refused. */
		if (operand->kind != RV_OPD_MEM)
			return 0;
		if (operand->reg < RV_X0 || operand->reg > RV_X31)
			return 0;
		if (operand->expr.modifier != 0 || !operand->expr.is_constant || operand->expr.value != 0)
			return 0;
		return 1;

	case RV_FO_BTARGET:
	case RV_FO_JTARGET:
		if (operand->kind != RV_OPD_IMM && operand->kind != RV_OPD_TARGET)
			return 0;
		return 1;

	case RV_FO_RM:
		if (operand->kind != RV_OPD_ROUND)
			return 0;
		return 1;

	case RV_FO_FENCE_PRED:
	case RV_FO_FENCE_SUCC:
		if (operand->kind != RV_OPD_FENCE_SET)
			return 0;
		return 1;

	default:
		break;
	}

	/* A position that takes nothing never matches. */
	return 0;
}

/*
 * Returns the hardware number of a register.
 */
static unsigned
rv_hw_number(
	cg_reg reg)
{
	/* An integer register is numbered from x0. */
	if (reg >= RV_X0 && reg <= RV_X31)
		return (unsigned)(reg - RV_X0);

	/* A floating register is numbered from f0. */
	if (reg >= RV_F0 && reg <= RV_F31)
		return (unsigned)(reg - RV_F0);

	/* Not a register of the CPU. */
	return 0;
}

/*
 * Builds an I-type word.
 *
 * Values referenced: [RVISA] "Base Instruction Formats", I-type: imm[11:0] in bits 31:20, rs1 19:15, funct3 14:12, rd 11:7, opcode 6:0.
 */
static uint32_t
rv_pack_i(
	unsigned opcode,
	unsigned funct3,
	unsigned rd,
	unsigned rs1,
	int64_t imm)
{
	uint32_t word;

	/* The 12-bit immediate is the top field; the others follow the fixed layout. */
	word = ((uint32_t)imm & 0xFFFU) << 20;
	word |= (rs1 & 0x1FU) << 15;
	word |= (funct3 & 0x7U) << 12;
	word |= (rd & 0x1FU) << 7;
	word |= opcode & 0x7FU;

	/* The completed word. */
	return word;
}

/*
 * Builds an S-type word.
 *
 * Values referenced: [RVISA] "Base Instruction Formats", S-type: imm[11:5] in bits 31:25, rs2 24:20, rs1 19:15, funct3 14:12, imm[4:0] 11:7, opcode 6:0.
 */
static uint32_t
rv_pack_s(
	unsigned opcode,
	unsigned funct3,
	unsigned rs1,
	unsigned rs2,
	int64_t imm)
{
	uint32_t word;
	uint32_t bits;

	/* The immediate is split around the register fields. */
	bits = (uint32_t)imm & 0xFFFU;
	word = ((bits >> 5) & 0x7FU) << 25;
	word |= (rs2 & 0x1FU) << 20;
	word |= (rs1 & 0x1FU) << 15;
	word |= (funct3 & 0x7U) << 12;
	word |= (bits & 0x1FU) << 7;
	word |= opcode & 0x7FU;

	/* The completed word. */
	return word;
}

/*
 * Builds a B-type word.
 *
 * Values referenced: [RVISA] "Immediate Encoding Variants": the B immediate is
 * imm[12|10:5] in bits 31:25 and imm[4:1|11] in bits 11:7 (bit 0 is not stored);
 * the opcode of a branch is 1100011.
 */
static uint32_t
rv_pack_b(
	unsigned funct3,
	unsigned rs1,
	unsigned rs2,
	int64_t imm)
{
	uint32_t word;
	uint32_t bits;

	/* The offset is scattered: bit 12 and bits 10:5 on top, bits 4:1 and bit 11 below. */
	bits = (uint32_t)imm & 0x1FFFU;
	word = ((bits >> 12) & 0x1U) << 31;
	word |= ((bits >> 5) & 0x3FU) << 25;
	word |= (rs2 & 0x1FU) << 20;
	word |= (rs1 & 0x1FU) << 15;
	word |= (funct3 & 0x7U) << 12;
	word |= ((bits >> 1) & 0xFU) << 8;
	word |= ((bits >> 11) & 0x1U) << 7;
	word |= 0x63U;

	/* The completed word. */
	return word;
}

/*
 * Builds a U-type word.
 *
 * Values referenced: [RVISA] "Base Instruction Formats", U-type: imm[31:12] in bits 31:12, rd 11:7, opcode 6:0.
 */
static uint32_t
rv_pack_u(
	unsigned opcode,
	unsigned rd,
	int64_t imm20)
{
	uint32_t word;

	/* The 20-bit field is the top of the word. */
	word = ((uint32_t)imm20 & 0xFFFFFU) << 12;
	word |= (rd & 0x1FU) << 7;
	word |= opcode & 0x7FU;

	/* The completed word. */
	return word;
}

/*
 * Builds a J-type word.
 *
 * Values referenced: [RVISA] "Immediate Encoding Variants": the J immediate is
 * imm[20|10:1|11|19:12] in bits 31:12; the opcode of jal is 1101111.
 */
static uint32_t
rv_pack_j(
	unsigned rd,
	int64_t imm)
{
	uint32_t word;
	uint32_t bits;

	/* The offset is scattered: bit 20, bits 10:1, bit 11 and bits 19:12. */
	bits = (uint32_t)imm & 0x1FFFFFU;
	word = ((bits >> 20) & 0x1U) << 31;
	word |= ((bits >> 1) & 0x3FFU) << 21;
	word |= ((bits >> 11) & 0x1U) << 20;
	word |= ((bits >> 12) & 0xFFU) << 12;
	word |= (rd & 0x1FU) << 7;
	word |= 0x6FU;

	/* The completed word. */
	return word;
}

/*
 * Encodes one real instruction from its form.
 */
static int
rv_encode_real(
	const struct rv_form *form,
	const struct rv_asm_inst *inst,
	unsigned aq,
	unsigned rl,
	struct rv_encoded *out,
	const char **message)
{
	struct rv_fields fields;
	int status;

	/* Takes the registers, the rounding mode, the fence sets and the immediate out of the operands. */
	status = rv_collect_operands(form, inst, &fields);
	if (status != 0) {
		*message = "invalid operands";
		return -1;
	}

	/* Builds the word, and the fixup of a symbol in its immediate. */
	status = rv_build_word(form, &fields, aq, rl, out, message);
	if (status != 0)
		return -1;

	/* Succeeded: one word is appended. */
	return 0;
}

/*
 * Expands a pseudo-instruction into real instructions.
 *
 * The expansions: nop is addi x0, x0, 0; mv is addi rd, rs, 0; neg is sub rd, x0, rs; not is xori rd, rs, -1;
 * seqz is sltiu rd, rs, 1; snez is sltu rd, x0, rs; sext.w is addiw rd, rs, 0; j is jal x0; jal with one
 * operand is jal ra; jr is jalr x0, 0(rs); jalr with one operand is jalr ra, 0(rs); ret is jalr x0, 0(ra);
 * beqz, bnez, blez, bgez, bltz and bgtz compare with x0; bgt, ble, bgtu and bleu swap their registers;
 * fence is fence iorw, iorw; fmv, fneg and fabs are the three sign injections with the source twice.
 *
 * Values referenced: [RVISA] RV32I "Integer Register-Immediate Instructions" and "Control Transfer
 * Instructions" for the instructions the pseudo-instructions are spelled with.
 */
static int
rv_expand_pseudo(
	const struct rv_pseudo *pseudo,
	const struct rv_asm_inst *inst,
	struct rv_encoded *out,
	const char **message)
{
	struct rv_asm_operand operands[4];
	int status;

	/* The instructions that need more than a rewrite have their own procedures. */
	if (pseudo->kind == RV_PS_CALL || pseudo->kind == RV_PS_TAIL) {
		status = rv_expand_call(pseudo, inst, out, message);
		if (status != 0)
			return -1;
		return 0;
	}
	if (pseudo->kind == RV_PS_LA || pseudo->kind == RV_PS_LLA) {
		status = rv_expand_address(pseudo, inst, out, message);
		if (status != 0)
			return -1;
		return 0;
	}
	if (pseudo->kind == RV_PS_LI) {
		status = rv_expand_constant(inst, out, message);
		if (status != 0)
			return -1;
		return 0;
	}

	/* The others are one real instruction with the operands rearranged. */
	status = 0;
	switch (pseudo->kind) {
	case RV_PS_NOP:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = rv_make_register(RV_X0);
		operands[2] = rv_make_immediate(0);
		status = rv_encode_template(inst, "addi", 3, operands, out, message);
		break;

	case RV_PS_MV:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = rv_make_immediate(0);
		status = rv_encode_template(inst, "addi", 3, operands, out, message);
		break;

	case RV_PS_NEG:
		operands[0] = inst->op[0];
		operands[1] = rv_make_register(RV_X0);
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "sub", 3, operands, out, message);
		break;

	case RV_PS_NOT:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = rv_make_immediate(-1);
		status = rv_encode_template(inst, "xori", 3, operands, out, message);
		break;

	case RV_PS_SEQZ:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = rv_make_immediate(1);
		status = rv_encode_template(inst, "sltiu", 3, operands, out, message);
		break;

	case RV_PS_SNEZ:
		operands[0] = inst->op[0];
		operands[1] = rv_make_register(RV_X0);
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "sltu", 3, operands, out, message);
		break;

	case RV_PS_SEXTW:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = rv_make_immediate(0);
		status = rv_encode_template(inst, "addiw", 3, operands, out, message);
		break;

	case RV_PS_J:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = inst->op[0];
		status = rv_encode_template(inst, "jal", 2, operands, out, message);
		break;

	case RV_PS_JAL:
		operands[0] = rv_make_register(RV_X1);
		operands[1] = inst->op[0];
		status = rv_encode_template(inst, "jal", 2, operands, out, message);
		break;

	case RV_PS_JALR:
		operands[0] = rv_make_register(RV_X1);
		operands[1] = rv_make_memory(inst->op[0].reg);
		status = rv_encode_template(inst, "jalr", 2, operands, out, message);
		break;

	case RV_PS_JR:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = rv_make_memory(inst->op[0].reg);
		status = rv_encode_template(inst, "jalr", 2, operands, out, message);
		break;

	case RV_PS_RET:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = rv_make_memory(RV_X1);
		status = rv_encode_template(inst, "jalr", 2, operands, out, message);
		break;

	case RV_PS_FENCE:
		operands[0] = rv_make_fence_set(15);
		operands[1] = rv_make_fence_set(15);
		status = rv_encode_template(inst, "fence", 2, operands, out, message);
		break;

	case RV_PS_BEQZ:
		operands[0] = inst->op[0];
		operands[1] = rv_make_register(RV_X0);
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "beq", 3, operands, out, message);
		break;

	case RV_PS_BNEZ:
		operands[0] = inst->op[0];
		operands[1] = rv_make_register(RV_X0);
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "bne", 3, operands, out, message);
		break;

	case RV_PS_BLEZ:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = inst->op[0];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "bge", 3, operands, out, message);
		break;

	case RV_PS_BGEZ:
		operands[0] = inst->op[0];
		operands[1] = rv_make_register(RV_X0);
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "bge", 3, operands, out, message);
		break;

	case RV_PS_BLTZ:
		operands[0] = inst->op[0];
		operands[1] = rv_make_register(RV_X0);
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "blt", 3, operands, out, message);
		break;

	case RV_PS_BGTZ:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = inst->op[0];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "blt", 3, operands, out, message);
		break;

	case RV_PS_BGT:
		operands[0] = inst->op[1];
		operands[1] = inst->op[0];
		operands[2] = inst->op[2];
		status = rv_encode_template(inst, "blt", 3, operands, out, message);
		break;

	case RV_PS_BLE:
		operands[0] = inst->op[1];
		operands[1] = inst->op[0];
		operands[2] = inst->op[2];
		status = rv_encode_template(inst, "bge", 3, operands, out, message);
		break;

	case RV_PS_BGTU:
		operands[0] = inst->op[1];
		operands[1] = inst->op[0];
		operands[2] = inst->op[2];
		status = rv_encode_template(inst, "bltu", 3, operands, out, message);
		break;

	case RV_PS_BLEU:
		operands[0] = inst->op[1];
		operands[1] = inst->op[0];
		operands[2] = inst->op[2];
		status = rv_encode_template(inst, "bgeu", 3, operands, out, message);
		break;

	case RV_PS_CSRR:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = rv_make_register(RV_X0);
		status = rv_encode_template(inst, "csrrs", 3, operands, out, message);
		break;

	case RV_PS_CSRW:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = inst->op[0];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "csrrw", 3, operands, out, message);
		break;

	case RV_PS_CSRS:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = inst->op[0];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "csrrs", 3, operands, out, message);
		break;

	case RV_PS_CSRC:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = inst->op[0];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "csrrc", 3, operands, out, message);
		break;

	case RV_PS_CSRWI:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = inst->op[0];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "csrrwi", 3, operands, out, message);
		break;

	case RV_PS_CSRSI:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = inst->op[0];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "csrrsi", 3, operands, out, message);
		break;

	case RV_PS_CSRCI:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = inst->op[0];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "csrrci", 3, operands, out, message);
		break;

	case RV_PS_RDTIME:
		operands[0] = inst->op[0];
		operands[1] = rv_make_immediate(0xC01);
		operands[2] = rv_make_register(RV_X0);
		status = rv_encode_template(inst, "csrrs", 3, operands, out, message);
		break;

	case RV_PS_RDCYCLE:
		operands[0] = inst->op[0];
		operands[1] = rv_make_immediate(0xC00);
		operands[2] = rv_make_register(RV_X0);
		status = rv_encode_template(inst, "csrrs", 3, operands, out, message);
		break;

	case RV_PS_RDINSTRET:
		operands[0] = inst->op[0];
		operands[1] = rv_make_immediate(0xC02);
		operands[2] = rv_make_register(RV_X0);
		status = rv_encode_template(inst, "csrrs", 3, operands, out, message);
		break;

	case RV_PS_FRCSR:
		operands[0] = inst->op[0];
		operands[1] = rv_make_immediate(0x003);
		operands[2] = rv_make_register(RV_X0);
		status = rv_encode_template(inst, "csrrs", 3, operands, out, message);
		break;

	case RV_PS_FSCSR:
		operands[0] = rv_make_register(RV_X0);
		operands[1] = rv_make_immediate(0x003);
		operands[2] = inst->op[inst->operand_count - 1];
		if (inst->operand_count == 2)
			operands[0] = inst->op[0];
		status = rv_encode_template(inst, "csrrw", 3, operands, out, message);
		break;

	case RV_PS_FMV_S:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "fsgnj.s", 3, operands, out, message);
		break;

	case RV_PS_FMV_D:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "fsgnj.d", 3, operands, out, message);
		break;

	case RV_PS_FNEG_S:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "fsgnjn.s", 3, operands, out, message);
		break;

	case RV_PS_FNEG_D:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "fsgnjn.d", 3, operands, out, message);
		break;

	case RV_PS_FABS_S:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "fsgnjx.s", 3, operands, out, message);
		break;

	case RV_PS_FABS_D:
		operands[0] = inst->op[0];
		operands[1] = inst->op[1];
		operands[2] = inst->op[1];
		status = rv_encode_template(inst, "fsgnjx.d", 3, operands, out, message);
		break;

	default:
		*message = "unknown instruction";
		return -1;
	}

	/* Reports whether the real instruction was encoded. */
	if (status != 0)
		return -1;

	/* Succeeded: the pseudo-instruction is expanded. */
	return 0;
}

/*
 * Parses a %name(expression) modifier into an expression with its number.
 */
static int
rv_parse_modifier(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *expr)
{
	struct as_token token;
	char name[RV_NAME_MAX];
	unsigned index;
	unsigned number;
	int accepted;
	int different;
	int status;

	/* The percent sign that begins the modifier. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_PUNCT || token.punct != '%') {
		zc_error(as_diag(ctx), as_location(ctx), "expected a relocation modifier");
		return -1;
	}

	/* The name of the modifier. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME || token.length >= sizeof(name)) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a relocation modifier name after the percent sign");
		return -1;
	}
	memcpy(name, token.text, token.length);
	name[token.length] = '\0';

	/* Looks the name up in the table of modifiers. */
	number = 0;
	for (index = 0;
	     rv_modifier_names[index].name != NULL;
	     index++) {
		different = strcmp(name, rv_modifier_names[index].name);
		if (different == 0)
			number = rv_modifier_names[index].number;
	}
	if (number == 0) {
		zc_error(as_diag(ctx), as_location(ctx), "unknown relocation modifier '%s'", name);
		return -1;
	}

	/* The expression in parentheses. */
	accepted = as_lex_accept(lex, '(');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected '(' after the modifier '%s'", name);
		return -1;
	}
	status = as_parse_expr(ctx, lex, expr);
	if (status != 0)
		return -1;
	accepted = as_lex_accept(lex, ')');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ')' after the expression of the modifier '%s'", name);
		return -1;
	}

	/* A modifier cannot be put on an expression that already has one. */
	if (expr->modifier != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "two modifiers on one expression");
		return -1;
	}

	/* Succeeded: the expression carries the modifier's number. */
	expr->modifier = number;
	return 0;
}

/*
 * Divides by 4096 rounding toward minus infinity, the shift the upper part of an address takes.
 *
 * The right shift of a negative number is implementation-defined in C89, so the quotient is made from the
 * magnitude.  The values passed are within 2^40, far from the limits of the type.
 */
static int64_t
rv_shift_down12(
	int64_t value)
{
	/* A non-negative number divides exactly as it is. */
	if (value >= 0)
		return value / 4096;

	/* A negative number rounds away from zero, which is toward minus infinity. */
	return -((-value + 4095) / 4096);
}

/*
 * Returns the low 12 bits of a value as the signed number an I or S immediate holds.
 */
static int64_t
rv_low12(
	int64_t value)
{
	uint64_t low;

	/* Takes the low bits and extends bit 11 into the upper ones. */
	low = (uint64_t)value & 0xFFFU;
	low ^= 0x800U;

	/* The signed value of the 12 bits. */
	return (int64_t)low - 0x800;
}

/*
 * Appends to steps the instructions that build value, and returns the new count.
 */
static unsigned
rv_constant_build(
	int64_t value,
	struct rv_const_step steps[8],
	unsigned count)
{
	int64_t upper;
	int64_t lower;
	int64_t rest;
	unsigned zeros;

	/* A value of 12 bits is one addi from the zero register. */
	if (value >= -2048 && value <= 2047) {
		steps[count].op = RV_ADDI;
		steps[count].imm = value;
		count++;
		return count;
	}

	/* A value of 32 bits is lui of the rounded upper part and addiw of the signed lower part. */
	if (value >= -2147483647 - 1 && value <= 2147483647) {
		upper = rv_shift_down12(value + 0x800);
		lower = value - upper * 4096;
		steps[count].op = RV_LUI;
		steps[count].imm = upper & 0xFFFFF;
		count++;
		if (lower != 0) {
			steps[count].op = RV_ADDIW;
			steps[count].imm = lower;
			count++;
		}
		return count;
	}

	/*
	 * A longer value is the upper bits built first, shifted up, and the low 12 bits added.  The upper bits
	 * are taken as a 52-bit signed number through unsigned arithmetic, and the zero bits they end in go to
	 * the shift so that the number built first is as short as it can be.
	 */
	lower = rv_low12(value);
	rest = (int64_t)zc_int_wrap(((uint64_t)value - (uint64_t)lower) >> 12, 52, 1);
	zeros = 0;
	while (rest % 2 == 0) {
		rest /= 2;
		zeros++;
	}
	count = rv_constant_build(rest, steps, count);
	steps[count].op = RV_SLLI;
	steps[count].imm = 12 + zeros;
	count++;
	if (lower != 0) {
		steps[count].op = RV_ADDI;
		steps[count].imm = lower;
		count++;
	}

	/* The steps appended so far. */
	return count;
}

/*
 * Finds a register by its name, which is not terminated.
 */
static const struct rv_register_name *
rv_register_lookup(
	const char *text,
	size_t length)
{
	size_t name_length;
	unsigned index;
	int different;

	/* Scans the table for the name. */
	for (index = 0;
	     rv_register_names[index].name != NULL;
	     index++) {
		name_length = strlen(rv_register_names[index].name);
		if (name_length != length)
			continue;
		different = memcmp(rv_register_names[index].name, text, length);
		if (different == 0)
			return &rv_register_names[index];
	}

	/* The name is not a register. */
	return NULL;
}

/*
 * Tells whether the written operands fit a row of operand kinds, where a rounding mode last in the row may be left out.
 */
static int
rv_operands_fit(
	const struct rv_asm_inst *inst,
	unsigned count,
	const unsigned char *operands)
{
	unsigned minimum;
	unsigned index;
	int matches;

	/* A rounding mode at the end of the row is optional. */
	minimum = count;
	if (count > 0 && operands[count - 1] == RV_FO_RM)
		minimum = count - 1;
	if (inst->operand_count < minimum || inst->operand_count > count)
		return 0;

	/* Each written operand must be what its position takes. */
	for (index = 0;
	     index < inst->operand_count;
	     index++) {
		matches = rv_operand_matches(&inst->op[index], operands[index]);
		if (!matches)
			return 0;
	}

	/* Every position fits. */
	return 1;
}

/*
 * Works out an immediate: 0 with the value of the field, 1 with the relocation of a symbol in it, or -1 with a message.
 *
 * Values referenced: [RVPSABI] "Relocations": which of the relocation types stands for which instruction
 * field (HI20 for lui, LO12_I and LO12_S for the I and S immediates, PCREL_HI20 for auipc, the _LO12 types
 * naming the label of the auipc, GOT_HI20, TLS_GOT_HI20, TLS_GD_HI20, TPREL_HI20, TPREL_LO12_I, TPREL_LO12_S,
 * TPREL_ADD, BRANCH and JAL).
 */
static int
rv_resolve_immediate(
	const struct as_expr *expr,
	unsigned placement,
	int64_t *value,
	uint32_t *reloc_type,
	const char **message)
{
	int64_t number;
	unsigned modifier;

	/* A difference of two symbols has no relocation in a field of an instruction. */
	modifier = expr->modifier;
	if (expr->minus_symbol != 0) {
		*message = "a difference of symbols is not allowed here";
		return -1;
	}

	/* A constant is a value: a modifier on it is a way of cutting the number. */
	if (expr->is_constant) {
		number = expr->value;
		*value = 0;
		if (modifier == RV_MOD_HI || modifier == RV_MOD_TPREL_HI) {
			if (placement != RV_PLACE_LUI) {
				*message = "this modifier is not allowed here";
				return -1;
			}
			if (number < -2147483647 - 1 || number > RV_UINT32_MAX) {
				*message = "value out of range";
				return -1;
			}
			*value = rv_shift_down12(number + 0x800) & 0xFFFFF;
			return 0;
		}
		if (modifier == RV_MOD_LO || modifier == RV_MOD_TPREL_LO) {
			if (placement != RV_PLACE_I12 && placement != RV_PLACE_S12) {
				*message = "this modifier is not allowed here";
				return -1;
			}
			*value = rv_low12(number);
			return 0;
		}
		if (modifier != 0) {
			*message = "this modifier needs a symbol";
			return -1;
		}

		/* A plain number must fit the field. */
		switch (placement) {
		case RV_PLACE_I12:
		case RV_PLACE_S12:
			if (number < -2048 || number > 2047) {
				*message = "immediate out of range";
				return -1;
			}
			break;

		case RV_PLACE_LUI:
		case RV_PLACE_AUIPC:
			if (number < 0 || number > 1048575) {
				*message = "immediate out of range";
				return -1;
			}
			break;

		case RV_PLACE_BRANCH:
			if ((number & 1) != 0) {
				*message = "branch offset is not even";
				return -1;
			}
			if (number < -4096 || number > 4094) {
				*message = "branch out of range";
				return -1;
			}
			break;

		case RV_PLACE_JAL:
			if ((number & 1) != 0) {
				*message = "jump offset is not even";
				return -1;
			}
			if (number < -1048576 || number > 1048574) {
				*message = "jump out of range";
				return -1;
			}
			break;

		default:
			*message = "this operand needs a symbol";
			return -1;
		}
		*value = number;
		return 0;
	}

	/* A symbol leaves its field clear and asks for a relocation by what the modifier says. */
	*value = 0;
	*reloc_type = 0;
	switch (placement) {
	case RV_PLACE_I12:
		if (modifier == RV_MOD_LO)
			*reloc_type = ZC_R_RISCV_LO12_I;
		if (modifier == RV_MOD_PCREL_LO)
			*reloc_type = ZC_R_RISCV_PCREL_LO12_I;
		if (modifier == RV_MOD_TPREL_LO)
			*reloc_type = ZC_R_RISCV_TPREL_LO12_I;
		break;

	case RV_PLACE_S12:
		if (modifier == RV_MOD_LO)
			*reloc_type = ZC_R_RISCV_LO12_S;
		if (modifier == RV_MOD_PCREL_LO)
			*reloc_type = ZC_R_RISCV_PCREL_LO12_S;
		if (modifier == RV_MOD_TPREL_LO)
			*reloc_type = ZC_R_RISCV_TPREL_LO12_S;
		break;

	case RV_PLACE_LUI:
		if (modifier == RV_MOD_HI)
			*reloc_type = ZC_R_RISCV_HI20;
		if (modifier == RV_MOD_TPREL_HI)
			*reloc_type = ZC_R_RISCV_TPREL_HI20;
		break;

	case RV_PLACE_AUIPC:
		if (modifier == RV_MOD_PCREL_HI)
			*reloc_type = ZC_R_RISCV_PCREL_HI20;
		if (modifier == RV_MOD_GOT_PCREL_HI)
			*reloc_type = ZC_R_RISCV_GOT_HI20;
		if (modifier == RV_MOD_TLS_IE_PCREL_HI)
			*reloc_type = ZC_R_RISCV_TLS_GOT_HI20;
		if (modifier == RV_MOD_TLS_GD_PCREL_HI)
			*reloc_type = ZC_R_RISCV_TLS_GD_HI20;
		break;

	case RV_PLACE_BRANCH:
		if (modifier == 0)
			*reloc_type = ZC_R_RISCV_BRANCH;
		break;

	case RV_PLACE_JAL:
		if (modifier == 0)
			*reloc_type = ZC_R_RISCV_JAL;
		break;

	case RV_PLACE_TPREL_ADD:
		if (modifier == RV_MOD_TPREL_ADD)
			*reloc_type = ZC_R_RISCV_TPREL_ADD;
		break;

	default:
		break;
	}

	/* A modifier that does not belong where it is written, or a symbol with no modifier where one is needed. */
	if (*reloc_type == 0) {
		if (modifier == 0 && placement != RV_PLACE_BRANCH && placement != RV_PLACE_JAL)
			*message = "a symbol here needs a modifier such as %hi or %lo";
		else
			*message = "this modifier is not allowed here";
		return -1;
	}

	/* Succeeded: the field stays clear for the relocation. */
	return 1;
}

/*
 * Adds a fixup record to an encoded instruction.
 */
static int
rv_add_fixup(
	struct rv_encoded *out,
	unsigned offset,
	unsigned size,
	uint32_t reloc_type,
	const struct as_expr *expr,
	const char **message)
{
	struct rv_enc_fixup *fixup;

	/* The record has room for three. */
	if (out->fixup_count >= 3) {
		*message = "too many relocations in one instruction";
		return -1;
	}

	/* Fills the record: where, how many bytes, which type and what it refers to. */
	fixup = &out->fixups[out->fixup_count];
	fixup->offset = offset;
	fixup->size = size;
	fixup->reloc_type = reloc_type;
	fixup->pc_relative = rv_reloc_is_pc_relative(reloc_type);
	fixup->keep_symbol = rv_reloc_keeps_symbol(reloc_type);
	fixup->expr = *expr;
	out->fixup_count++;

	/* Succeeded: the record is added. */
	return 0;
}

/*
 * Tells whether the assembler may resolve a relocation inside the object: only the distances of a branch, jump or call.
 */
static int
rv_reloc_is_pc_relative(
	uint32_t reloc_type)
{
	/* The relocations that are the distance between two places of the same object. */
	if (reloc_type == ZC_R_RISCV_BRANCH)
		return 1;
	if (reloc_type == ZC_R_RISCV_JAL)
		return 1;
	if (reloc_type == ZC_R_RISCV_CALL_PLT)
		return 1;

	/* The others are left to the linker, or are not distances. */
	return 0;
}

/*
 * Tells whether the symbol of a relocation must stay as it is: the label a pcrel_lo names, and the GOT and TLS references.
 */
static int
rv_reloc_keeps_symbol(
	uint32_t reloc_type)
{
	/* The relocations whose symbol is looked up by identity. */
	if (reloc_type == ZC_R_RISCV_PCREL_LO12_I)
		return 1;
	if (reloc_type == ZC_R_RISCV_PCREL_LO12_S)
		return 1;
	if (reloc_type == ZC_R_RISCV_GOT_HI20)
		return 1;
	if (reloc_type == ZC_R_RISCV_TLS_GOT_HI20)
		return 1;
	if (reloc_type == ZC_R_RISCV_TLS_GD_HI20)
		return 1;

	/* The others may be rewritten against the symbol of their section. */
	return 0;
}

/*
 * Takes the registers, the rounding mode, the fence sets and the immediate out of the written operands.
 */
static int
rv_collect_operands(
	const struct rv_form *form,
	const struct rv_asm_inst *inst,
	struct rv_fields *fields)
{
	const struct rv_asm_operand *operand;
	unsigned index;

	/* The rounding mode is the form's default until an operand says otherwise. */
	memset(fields, 0, sizeof(*fields));
	fields->rm = form->funct3;

	/* Each written operand supplies the field its position names. */
	for (index = 0;
	     index < inst->operand_count;
	     index++) {
		operand = &inst->op[index];
		switch (form->operands[index]) {
		case RV_FO_XD:
		case RV_FO_FD:
			fields->rd = rv_hw_number(operand->reg);
			break;

		case RV_FO_XS1:
		case RV_FO_FS1:
			fields->rs1 = rv_hw_number(operand->reg);
			break;

		case RV_FO_XS2:
		case RV_FO_FS2:
			fields->rs2 = rv_hw_number(operand->reg);
			break;

		case RV_FO_IMM12:
		case RV_FO_IMM20:
		case RV_FO_SHAMT6:
		case RV_FO_SHAMT5:
		case RV_FO_UIMM5:
		case RV_FO_BTARGET:
		case RV_FO_JTARGET:
			fields->immediate = &operand->expr;
			break;

		case RV_FO_CSR:
			fields->csr = &operand->expr;
			break;

		case RV_FO_MEM:
			fields->rs1 = rv_hw_number(operand->reg);
			fields->immediate = &operand->expr;
			break;

		case RV_FO_MEM0:
			fields->rs1 = rv_hw_number(operand->reg);
			break;

		case RV_FO_RM:
			fields->rm = operand->value;
			break;

		case RV_FO_FENCE_PRED:
			fields->pred = operand->value;
			break;

		case RV_FO_FENCE_SUCC:
			fields->succ = operand->value;
			break;

		default:
			return -1;
		}
	}

	/* Succeeded: the fields are collected. */
	return 0;
}

/*
 * Builds the word of a real instruction from its fields, and appends it with the fixup of a symbol in its immediate.
 */
static int
rv_build_word(
	const struct rv_form *form,
	const struct rv_fields *fields,
	unsigned aq,
	unsigned rl,
	struct rv_encoded *out,
	const char **message)
{
	uint32_t word;
	uint32_t reloc_type;
	unsigned index;
	int is_immediate_format;
	int status;

	/* The formats with an immediate, an offset or a target are built apart from those of registers and fixed bits. */
	word = 0;
	reloc_type = 0;
	is_immediate_format = 0;
	if (form->format == RV_FMT_I || form->format == RV_FMT_S || form->format == RV_FMT_B)
		is_immediate_format = 1;
	if (form->format == RV_FMT_U || form->format == RV_FMT_J)
		is_immediate_format = 1;
	if (is_immediate_format)
		status = rv_build_immediate_word(form, fields, &word, &reloc_type, message);
	else
		status = rv_build_register_word(form, fields, aq, rl, &word, &reloc_type, message);
	if (status != 0)
		return -1;

	/* Appends the word, and the fixup that goes with its immediate. */
	index = out->word_count;
	if (index >= 8) {
		*message = "too many words in one instruction";
		return -1;
	}
	out->words[index] = word;
	out->word_count++;
	if (reloc_type != 0) {
		status = rv_add_fixup(out, index * 4, 4, reloc_type, fields->immediate, message);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the word is appended. */
	return 0;
}

/*
 * Builds the word of an instruction whose fields are registers or fixed bits, and no immediate beyond a shift amount and the marker of tprel_add.
 *
 * Values referenced: [RVISA] "Base Instruction Formats" R-type (funct7 31:25, rs2 24:20, rs1 19:15,
 * funct3 14:12, rd 11:7, opcode 6:0); RV64I shifts (funct6 in 31:26, shamt in 25:20) and the
 * 32-bit shifts (funct7, shamt in 24:20); "A" Standard Extension (funct5 31:27, aq 26, rl 25);
 * FENCE (fm 31:28, pred 27:24, succ 23:20); ECALL and EBREAK (imm12 31:20, everything else zero).
 */
static int
rv_build_register_word(
	const struct rv_form *form,
	const struct rv_fields *fields,
	unsigned aq,
	unsigned rl,
	uint32_t *word,
	uint32_t *reloc_type,
	const char **message)
{
	int64_t shift_amount;
	int64_t unused_value;
	int64_t csr_number;
	int64_t source;
	unsigned rm;
	unsigned rs2;
	unsigned pred;
	unsigned succ;
	int status;

	/* The rounding mode of a floating instruction: forced by the form, or written, or dynamic. */
	rm = fields->rm;
	if (form->rm_fixed != 0xFF)
		rm = form->rm_fixed;

	/* The second source register, or the fixed field in its place. */
	rs2 = fields->rs2;
	if (form->format == RV_FMT_R_UNARY)
		rs2 = form->rs2_fixed;

	/* The shifts take their amount as an immediate of the same word. */
	shift_amount = 0;
	if (form->format == RV_FMT_I_SHIFT64) {
		status = rv_shamt_value(fields->immediate, 63, &shift_amount, message);
		if (status != 0)
			return -1;
	}
	if (form->format == RV_FMT_I_SHIFT32) {
		status = rv_shamt_value(fields->immediate, 31, &shift_amount, message);
		if (status != 0)
			return -1;
	}

	/* The add of the thread-pointer sequence carries a marker operand that is a relocation and no field. */
	if (form->format == RV_FMT_R && fields->immediate != NULL) {
		status = rv_resolve_immediate(fields->immediate, RV_PLACE_TPREL_ADD, &unused_value, reloc_type, message);
		if (status < 0)
			return -1;
		if (status == 0) {
			*message = "this operand needs a symbol";
			return -1;
		}
	}

	/* The fields of each format. */
	switch (form->format) {
	case RV_FMT_R:
		*word = ((uint32_t)form->funct7 << 25) | (rs2 << 20) | (fields->rs1 << 15) | ((uint32_t)form->funct3 << 12) | (fields->rd << 7) | form->opcode;
		break;

	case RV_FMT_R_RM:
	case RV_FMT_R_UNARY:
		*word = ((uint32_t)form->funct7 << 25) | (rs2 << 20) | (fields->rs1 << 15) | (rm << 12) | (fields->rd << 7) | form->opcode;
		break;

	case RV_FMT_I_SHIFT64:
		*word = ((uint32_t)form->funct7 << 26) | ((uint32_t)shift_amount << 20) | (fields->rs1 << 15) | ((uint32_t)form->funct3 << 12) | (fields->rd << 7) | form->opcode;
		break;

	case RV_FMT_I_SHIFT32:
		*word = ((uint32_t)form->funct7 << 25) | ((uint32_t)shift_amount << 20) | (fields->rs1 << 15) | ((uint32_t)form->funct3 << 12) | (fields->rd << 7) | form->opcode;
		break;

	case RV_FMT_AMO:
		*word = ((uint32_t)form->funct7 << 27) | (aq << 26) | (rl << 25) | (fields->rs2 << 20) | (fields->rs1 << 15) | ((uint32_t)form->funct3 << 12) | (fields->rd << 7) | form->opcode;
		break;

	case RV_FMT_FENCE:
		/* A fence with no operands has its sets fixed in the form; the others take them as written. */
		pred = fields->pred;
		succ = fields->succ;
		if (form->operand_count == 0) {
			pred = form->rs2_fixed >> 4;
			succ = form->rs2_fixed & 0xFU;
		}
		*word = ((uint32_t)form->funct7 << 28) | (pred << 24) | (succ << 20) | ((uint32_t)form->funct3 << 12) | form->opcode;
		break;

	case RV_FMT_CSR:
		/* The CSR number is a constant of 12 bits; the source is a register, or a constant of 5 bits for the immediate forms. */
		status = rv_csr_value(fields->csr, &csr_number, message);
		if (status != 0)
			return -1;

		source = fields->rs1;
		if (form->operands[2] == RV_FO_UIMM5) {
			status = rv_uimm5_value(fields->immediate, &source, message);
			if (status != 0)
				return -1;
		}

		*word = ((uint32_t)csr_number << 20) | ((uint32_t)source << 15) | ((uint32_t)form->funct3 << 12) | (fields->rd << 7) | form->opcode;
		break;

	case RV_FMT_SYSTEM:
		*word = ((uint32_t)form->funct7 << 25) | ((uint32_t)form->rs2_fixed << 20) | form->opcode;
		break;

	default:
		*message = "invalid operands";
		return -1;
	}

	/* Succeeded: the word is built. */
	return 0;
}

/*
 * Builds the word of an instruction with an immediate, offset or target, and names the relocation a symbol in it needs.
 *
 * Values referenced: [RVISA] "Base Instruction Formats" and "Immediate Encoding Variants" (the I, S, B, U
 * and J immediates), through rv_pack_i, rv_pack_s, rv_pack_b, rv_pack_u and rv_pack_j.
 */
static int
rv_build_immediate_word(
	const struct rv_form *form,
	const struct rv_fields *fields,
	uint32_t *word,
	uint32_t *reloc_type,
	const char **message)
{
	int64_t value;
	unsigned placement;
	int status;

	/* Chooses where the immediate sits, which decides what a modifier on it means. */
	placement = RV_PLACE_I12;
	if (form->format == RV_FMT_S)
		placement = RV_PLACE_S12;
	if (form->format == RV_FMT_B)
		placement = RV_PLACE_BRANCH;
	if (form->format == RV_FMT_J)
		placement = RV_PLACE_JAL;
	if (form->format == RV_FMT_U) {
		placement = RV_PLACE_AUIPC;
		if (form->opcode == 0x37)
			placement = RV_PLACE_LUI;
	}

	/* Works out the field, or the relocation that will fill it. */
	status = rv_resolve_immediate(fields->immediate, placement, &value, reloc_type, message);
	if (status < 0)
		return -1;
	if (status == 0)
		*reloc_type = 0;

	/* Packs the word by the format. */
	switch (form->format) {
	case RV_FMT_I:
		*word = rv_pack_i(form->opcode, form->funct3, fields->rd, fields->rs1, value);
		break;

	case RV_FMT_S:
		*word = rv_pack_s(form->opcode, form->funct3, fields->rs1, fields->rs2, value);
		break;

	case RV_FMT_B:
		*word = rv_pack_b(form->funct3, fields->rs1, fields->rs2, value);
		break;

	case RV_FMT_U:
		*word = rv_pack_u(form->opcode, fields->rd, value);
		break;

	default:
		*word = rv_pack_j(fields->rd, value);
		break;
	}

	/* Succeeded: the word is packed. */
	return 0;
}

/*
 * Reads a shift amount that must be a plain number from 0 to limit.
 */
static int
rv_shamt_value(
	const struct as_expr *expr,
	int64_t limit,
	int64_t *value,
	const char **message)
{
	/* A shift amount is a number written out. */
	if (expr == NULL || !expr->is_constant || expr->modifier != 0) {
		*message = "the shift amount must be a constant";
		return -1;
	}

	/* The amount fits the field. */
	if (expr->value < 0 || expr->value > limit) {
		*message = "shift amount out of range";
		return -1;
	}

	/* Succeeded: the amount is read. */
	*value = expr->value;
	return 0;
}

/*
 * Reads the CSR of a Zicsr instruction: a constant from 0 to 4095.
 */
static int
rv_csr_value(
	const struct as_expr *expr,
	int64_t *value,
	const char **message)
{
	/* A CSR is a name that was read as its number, or a number written out. */
	if (expr == NULL || !expr->is_constant || expr->modifier != 0) {
		*message = "the CSR must be a constant or the name of a known CSR";
		return -1;
	}

	/* The number fits its 12-bit field. */
	if (expr->value < 0 || expr->value > 4095) {
		*message = "CSR number out of range";
		return -1;
	}

	/* Succeeded: the number is read. */
	*value = expr->value;
	return 0;
}

/*
 * Reads the immediate of the Zicsr forms that take one: a constant from 0 to 31.
 */
static int
rv_uimm5_value(
	const struct as_expr *expr,
	int64_t *value,
	const char **message)
{
	/* The immediate is a number written out. */
	if (expr == NULL || !expr->is_constant || expr->modifier != 0) {
		*message = "the immediate must be a constant";
		return -1;
	}

	/* The number fits its 5-bit field. */
	if (expr->value < 0 || expr->value > 31) {
		*message = "immediate out of range";
		return -1;
	}

	/* Succeeded: the immediate is read. */
	*value = expr->value;
	return 0;
}

/*
 * Builds a register operand of an integer or a floating register.
 */
static struct rv_asm_operand
rv_make_register(
	cg_reg reg)
{
	struct rv_asm_operand operand;

	/* The class of the register decides the kind. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = RV_OPD_XREG;
	if (reg >= RV_F0 && reg <= RV_F31)
		operand.kind = RV_OPD_FREG;
	operand.reg = reg;

	/* The operand. */
	return operand;
}

/*
 * Builds an immediate operand of a constant.
 */
static struct rv_asm_operand
rv_make_immediate(
	int64_t value)
{
	struct rv_asm_operand operand;

	/* A constant expression with no symbol. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = RV_OPD_IMM;
	operand.expr.is_constant = 1;
	operand.expr.value = value;

	/* The operand. */
	return operand;
}

/*
 * Builds a memory operand of a base register with no offset.
 */
static struct rv_asm_operand
rv_make_memory(
	cg_reg base)
{
	struct rv_asm_operand operand;

	/* An offset of zero from the base register. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = RV_OPD_MEM;
	operand.reg = base;
	operand.expr.is_constant = 1;

	/* The operand. */
	return operand;
}

/*
 * Builds a fence set operand.
 */
static struct rv_asm_operand
rv_make_fence_set(
	unsigned value)
{
	struct rv_asm_operand operand;

	/* The four bits of the set. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = RV_OPD_FENCE_SET;
	operand.value = value;

	/* The operand. */
	return operand;
}

/*
 * Encodes the real instruction a pseudo-instruction stands for and appends its word and fixup.
 */
static int
rv_encode_template(
	const struct rv_asm_inst *inst,
	const char *mnemonic,
	unsigned count,
	const struct rv_asm_operand *operands,
	struct rv_encoded *out,
	const char **message)
{
	struct rv_asm_inst real;
	const struct rv_form *first;
	const struct rv_form *form;
	unsigned aq;
	unsigned rl;
	unsigned index;
	int different;
	int fits;
	int status;

	/* The real instruction as it would have been written. */
	memset(&real, 0, sizeof(real));
	real.mnemonic = mnemonic;
	real.operand_count = count;
	real.loc = inst->loc;
	for (index = 0;
	     index < count;
	     index++)
		real.op[index] = operands[index];

	/* Tries the rows of the mnemonic for one the operands fit. */
	first = rv_find_form(mnemonic, &aq, &rl);
	form = first;
	while (form != NULL && form->mnemonic != NULL) {
		different = strcmp(form->mnemonic, first->mnemonic);
		if (different != 0)
			break;
		fits = rv_operands_fit(&real, form->operand_count, form->operands);
		if (fits) {
			status = rv_encode_real(form, &real, 0, 0, out, message);
			if (status != 0)
				return -1;

			/* Succeeded: the real instruction is appended. */
			return 0;
		}
		form++;
	}

	/* The expansion did not fit its own instruction: the written operands were wrong for it. */
	*message = "invalid operands";
	return -1;
}

/*
 * Expands call and tail: an auipc and a jalr of the same register, with one relocation over both.
 *
 * The register of the pair is ra for a call (the jalr links) and t1 for a tail (the jalr discards the link),
 * so that a tail call leaves the argument registers and ra alone.
 *
 * Values referenced: [RVPSABI] "Relocations": R_RISCV_CALL_PLT covers an auipc and a jalr, 8 bytes.
 */
static int
rv_expand_call(
	const struct rv_pseudo *pseudo,
	const struct rv_asm_inst *inst,
	struct rv_encoded *out,
	const char **message)
{
	const struct as_expr *target;
	struct as_expr marked;
	unsigned scratch;
	unsigned link;
	int64_t value;
	int64_t upper;
	int64_t lower;
	int status;

	/* The target is a symbol, optionally with @plt, or a plain offset. */
	target = &inst->op[0].expr;
	if (target->modifier != 0 && target->modifier != RV_MOD_PLT) {
		*message = "this modifier is not allowed here";
		return -1;
	}
	if (target->minus_symbol != 0) {
		*message = "a difference of symbols is not allowed here";
		return -1;
	}

	/* The register that holds the address, and the register the jalr links into. */
	scratch = 1;
	link = 1;
	if (pseudo->kind == RV_PS_TAIL) {
		scratch = 6;
		link = 0;
	}

	/* A plain offset is split into the two immediates at once. */
	value = 0;
	if (target->is_constant) {
		value = target->value;
		upper = rv_shift_down12(value + 0x800);
		lower = value - upper * 4096;
		if (upper < -524288 || upper > 524287) {
			*message = "call target out of range";
			return -1;
		}
		out->words[0] = rv_pack_u(0x17, scratch, upper);
		out->words[1] = rv_pack_i(0x67, 0, link, scratch, lower);
		out->word_count = 2;
		return 0;
	}

	/* A symbol leaves both fields clear and one relocation covers the two words. */
	out->words[0] = rv_pack_u(0x17, scratch, 0);
	out->words[1] = rv_pack_i(0x67, 0, link, scratch, 0);
	out->word_count = 2;
	marked = *target;
	marked.modifier = RV_MOD_PLT;
	status = rv_add_fixup(out, 0, 8, ZC_R_RISCV_CALL_PLT, &marked, message);
	if (status != 0)
		return -1;

	/* Succeeded: the pair is encoded. */
	return 0;
}

/*
 * Expands la and lla: an auipc and a second instruction with a pair of relocations.
 *
 * la goes through the global offset table (an ld of the slot), lla is the address itself (an addi).  The
 * second instruction names the auipc by a label the assembler makes (the expression of its relocation
 * is left without a symbol for the caller to fill in).
 *
 * Values referenced: [RVPSABI] "Relocations": R_RISCV_GOT_HI20 and R_RISCV_PCREL_HI20 on the auipc,
 * R_RISCV_PCREL_LO12_I on the instruction after it.
 */
static int
rv_expand_address(
	const struct rv_pseudo *pseudo,
	const struct rv_asm_inst *inst,
	struct rv_encoded *out,
	const char **message)
{
	struct as_expr marked;
	struct as_expr low;
	unsigned rd;
	int status;

	/* The address of a symbol: a number has no relocation to ask for. */
	if (inst->op[1].expr.is_constant || inst->op[1].expr.modifier != 0 || inst->op[1].expr.minus_symbol != 0) {
		*message = "the address needs a symbol";
		return -1;
	}

	/* The first instruction is an auipc into the destination, and the second works on the same register. */
	rd = rv_hw_number(inst->op[0].reg);
	out->words[0] = rv_pack_u(0x17, rd, 0);
	if (pseudo->kind == RV_PS_LA)
		out->words[1] = rv_pack_i(0x03, 3, rd, rd, 0);
	else
		out->words[1] = rv_pack_i(0x13, 0, rd, rd, 0);
	out->word_count = 2;

	/* The relocation of the auipc. */
	marked = inst->op[1].expr;
	marked.modifier = RV_MOD_PCREL_HI;
	if (pseudo->kind == RV_PS_LA)
		marked.modifier = RV_MOD_GOT_PCREL_HI;
	if (pseudo->kind == RV_PS_LA)
		status = rv_add_fixup(out, 0, 4, ZC_R_RISCV_GOT_HI20, &marked, message);
	else
		status = rv_add_fixup(out, 0, 4, ZC_R_RISCV_PCREL_HI20, &marked, message);
	if (status != 0)
		return -1;

	/* The relocation of the second instruction, which names the auipc by a label the caller supplies. */
	memset(&low, 0, sizeof(low));
	low.modifier = RV_MOD_PCREL_LO;
	status = rv_add_fixup(out, 4, 4, ZC_R_RISCV_PCREL_LO12_I, &low, message);
	if (status != 0)
		return -1;

	/* Succeeded: the pair is encoded. */
	return 0;
}

/*
 * Expands li: the steps of rv_constant_steps, each a real instruction on the destination register.
 */
static int
rv_expand_constant(
	const struct rv_asm_inst *inst,
	struct rv_encoded *out,
	const char **message)
{
	struct rv_const_step steps[8];
	struct rv_asm_operand operands[3];
	unsigned count;
	unsigned index;
	int status;

	/* The value is a number written out; a symbol cannot be loaded this way. */
	if (!inst->op[1].expr.is_constant || inst->op[1].expr.modifier != 0) {
		*message = "li needs a constant";
		return -1;
	}

	/* Splits the value into steps. */
	count = rv_constant_steps(inst->op[1].expr.value, steps);

	/* Encodes each step on the destination register. */
	for (index = 0;
	     index < count;
	     index++) {
		operands[0] = inst->op[0];
		status = 0;
		switch (steps[index].op) {
		case RV_LUI:
			operands[1] = rv_make_immediate(steps[index].imm);
			status = rv_encode_template(inst, "lui", 2, operands, out, message);
			break;

		case RV_ADDIW:
			operands[1] = inst->op[0];
			operands[2] = rv_make_immediate(steps[index].imm);
			status = rv_encode_template(inst, "addiw", 3, operands, out, message);
			break;

		case RV_SLLI:
			operands[1] = inst->op[0];
			operands[2] = rv_make_immediate(steps[index].imm);
			status = rv_encode_template(inst, "slli", 3, operands, out, message);
			break;

		default:
			/* The first addi starts from the zero register; later ones add to the register itself. */
			operands[1] = inst->op[0];
			if (index == 0)
				operands[1] = rv_make_register(RV_X0);
			operands[2] = rv_make_immediate(steps[index].imm);
			status = rv_encode_template(inst, "addi", 3, operands, out, message);
			break;
		}
		if (status != 0)
			return -1;
	}

	/* Succeeded: the constant is built. */
	return 0;
}

/*
 * Parses one operand, reading the rounding mode names and the fence sets only where the caller allows them.
 */
static int
rv_parse_operand_names(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct rv_asm_operand *operand,
	unsigned names)
{
	struct as_token token;
	const struct rv_register_name *entry;
	char name[RV_NAME_MAX];
	unsigned index;
	unsigned set;
	int different;
	int found;
	int status;

	/* Starts from an operand that is nothing yet. */
	memset(operand, 0, sizeof(*operand));

	/* Looks at how the operand begins. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_END) {
		zc_error(as_diag(ctx), as_location(ctx), "expected an operand");
		return -1;
	}

	/* A percent sign begins a modifier, the offset of a memory operand or an immediate. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '%') {
		operand->kind = RV_OPD_IMM;
		status = rv_parse_modifier(ctx, lex, &operand->expr);
		if (status != 0)
			return -1;
		status = rv_parse_base_suffix(ctx, lex, operand);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A parenthesis begins either a base register alone or a parenthesized expression. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '(') {
		found = rv_parse_bare_memory(lex, operand);
		if (found < 0)
			return -1;
		if (found > 0)
			return 0;
	}

	/* A name may be a register, a rounding mode or a fence set; anything else is a symbol. */
	if (token.kind == AS_TOK_NAME && token.length < sizeof(name)) {
		entry = rv_register_lookup(token.text, token.length);
		/* The operand of call and tail is a symbol even when it is spelled like a register. */
		if ((names & RV_NAMES_SYMBOL) != 0)
			entry = NULL;
		if (entry != NULL) {
			as_lex_next(lex, &token);
			operand->kind = RV_OPD_XREG;
			if (entry->reg >= RV_F0)
				operand->kind = RV_OPD_FREG;
			operand->reg = entry->reg;
			return 0;
		}

		/* A rounding mode, where the instruction takes one. */
		memcpy(name, token.text, token.length);
		name[token.length] = '\0';
		if ((names & RV_NAMES_ROUND) != 0) {
			for (index = 0;
			     rv_round_names[index].name != NULL;
			     index++) {
				different = strcmp(name, rv_round_names[index].name);
				if (different == 0) {
					as_lex_next(lex, &token);
					operand->kind = RV_OPD_ROUND;
					operand->value = rv_round_names[index].number;
					return 0;
				}
			}
		}

		/* A set of the letters i, o, r and w, where the instruction takes one. */
		if ((names & RV_NAMES_FENCE) != 0) {
			found = rv_fence_set_value(name, token.length, &set);
			if (found) {
				as_lex_next(lex, &token);
				operand->kind = RV_OPD_FENCE_SET;
				operand->value = set;
				return 0;
			}
		}
	}

	/* The name of a CSR, where the instruction takes one: the operand is its number. */
	if (token.kind == AS_TOK_NAME && token.length < sizeof(name) && (names & RV_NAMES_CSR) != 0) {
		memcpy(name, token.text, token.length);
		name[token.length] = '\0';
		for (index = 0;
		     rv_csr_names[index].name != NULL;
		     index++) {
			different = strcmp(name, rv_csr_names[index].name);
			if (different == 0) {
				as_lex_next(lex, &token);
				operand->kind = RV_OPD_IMM;
				operand->expr.is_constant = 1;
				operand->expr.value = (int64_t)rv_csr_names[index].number;
				return 0;
			}
		}
	}

	/* Anything else is an expression: an immediate, a target, or the offset of a memory operand. */
	operand->kind = RV_OPD_IMM;
	status = as_parse_expr(ctx, lex, &operand->expr);
	if (status != 0)
		return -1;
	status = rv_parse_base_suffix(ctx, lex, operand);
	if (status != 0)
		return -1;

	/* Succeeded: the operand is parsed. */
	return 0;
}

/*
 * Reads the (base) that may follow an offset: the operand becomes a memory operand.
 */
static int
rv_parse_base_suffix(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct rv_asm_operand *operand)
{
	struct as_token token;
	const struct rv_register_name *entry;
	int accepted;
	int status;

	/* No parenthesis means the expression stands alone. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_PUNCT || token.punct != '(')
		return 0;

	/* The base register is an integer register in parentheses. */
	as_lex_next(lex, &token);
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	entry = NULL;
	if (token.kind == AS_TOK_NAME)
		entry = rv_register_lookup(token.text, token.length);
	if (entry == NULL || entry->reg > RV_X31) {
		zc_error(as_diag(ctx), as_location(ctx), "expected an integer base register");
		return -1;
	}
	accepted = as_lex_accept(lex, ')');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ')' after the base register");
		return -1;
	}

	/* Succeeded: the offset and the base are one memory operand. */
	operand->kind = RV_OPD_MEM;
	operand->reg = entry->reg;
	return 0;
}

/*
 * Tries to read "(base)" with no offset: 1 when it was, 0 when the parenthesis begins an expression (the lexer is left as it was), -1 after a diagnostic.
 */
static int
rv_parse_bare_memory(
	struct as_lexer *lex,
	struct rv_asm_operand *operand)
{
	struct as_token token;
	const struct rv_register_name *entry;
	struct as_token saved_peeked;
	struct zc_loc saved_loc;
	size_t saved_position;
	int saved_has_peeked;
	int accepted;
	int status;

	/* Remembers where the lexer is, so that an expression can be read from the parenthesis if this is not a base. */
	saved_position = lex->position;
	saved_peeked = lex->peeked;
	saved_has_peeked = lex->has_peeked;
	saved_loc = lex->loc;

	/* Consumes the parenthesis and looks at what follows. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	entry = NULL;
	if (token.kind == AS_TOK_NAME)
		entry = rv_register_lookup(token.text, token.length);

	/* An integer register and the closing parenthesis make a memory operand with offset zero. */
	if (entry != NULL && entry->reg <= RV_X31) {
		as_lex_next(lex, &token);
		accepted = as_lex_accept(lex, ')');
		if (accepted) {
			*operand = rv_make_memory(entry->reg);
			return 1;
		}
	}

	/* Anything else: the parenthesis belongs to an expression. */
	lex->position = saved_position;
	lex->peeked = saved_peeked;
	lex->has_peeked = saved_has_peeked;
	lex->loc = saved_loc;
	return 0;
}

/*
 * Reads a fence set: one to four of the letters i, o, r and w, each once, in that order.
 *
 * Values referenced: [RVISA] RV32I "Memory Ordering Instructions": the bits of pred and succ are I = 8, O = 4, R = 2, W = 1.
 */
static int
rv_fence_set_value(
	const char *text,
	size_t length,
	unsigned *value)
{
	size_t index;
	unsigned previous;
	unsigned bit;
	unsigned set;

	/* A set has between one and four letters. */
	if (length == 0 || length > 4)
		return 0;

	/* Each letter is one bit; the letters come in the order i, o, r, w, each at most once. */
	set = 0;
	previous = 16;
	for (index = 0;
	     index < length;
	     index++) {
		bit = 0;
		if (text[index] == 'i')
			bit = 8;
		if (text[index] == 'o')
			bit = 4;
		if (text[index] == 'r')
			bit = 2;
		if (text[index] == 'w')
			bit = 1;
		if (bit == 0)
			return 0;
		if (bit >= previous)
			return 0;
		previous = bit;
		set |= bit;
	}

	/* Succeeded: the set is read. */
	*value = set;
	return 1;
}

/*
 * Tells which special names an instruction's operands may contain: rounding modes after a floating mnemonic, fence sets after a fence.
 */
static unsigned
rv_names_for_mnemonic(
	const char *mnemonic)
{
	int different;

	/* A fence takes the sets. */
	different = strncmp(mnemonic, "fence", 5);
	if (different == 0)
		return RV_NAMES_FENCE;

	/* The Zicsr instructions take the name of a CSR. */
	different = strncmp(mnemonic, "csr", 3);
	if (different == 0)
		return RV_NAMES_CSR;

	/* Every floating instruction begins with an f and may take a rounding mode. */
	if (mnemonic[0] == 'f')
		return RV_NAMES_ROUND;

	/* No other instruction has such operands. */
	return 0;
}

/*
 * Tells whether an instruction's last operand is a branch, jump or call target.
 */
static int
rv_is_target_mnemonic(
	const char *mnemonic)
{
	static const char *const names[] = {
		"beq", "bne", "blt", "bge", "bltu", "bgeu", "beqz", "bnez", "blez", "bgez", "bltz", "bgtz",
		"bgt", "ble", "bgtu", "bleu", "j", "jal", "call", "tail", NULL
	};
	unsigned index;
	int different;

	/* Scans the mnemonics that end in a target. */
	for (index = 0;
	     names[index] != NULL;
	     index++) {
		different = strcmp(mnemonic, names[index]);
		if (different == 0)
			return 1;
	}

	/* The others have no target. */
	return 0;
}

/*
 * Appends the decimal digits of a number to a buffer.
 */
static void
rv_append_decimal(
	char *buffer,
	size_t *length,
	uint64_t value)
{
	char digits[24];
	unsigned count;

	/* Takes the digits from the least significant. */
	count = 0;
	do {
		digits[count] = (char)('0' + (value % 10));
		count++;
		value /= 10;
	} while (value != 0);

	/* Writes them most significant first. */
	while (count > 0) {
		count--;
		buffer[*length] = digits[count];
		(*length)++;
	}
}

/*
 * Replaces the bits of a word in place: those outside keep_mask are taken from bits.
 */
static void
rv_replace_bits(
	unsigned char *place,
	uint32_t keep_mask,
	uint32_t bits)
{
	uint32_t word;

	/* Keeps the fields of the instruction that are not the immediate and puts the new immediate in. */
	word = (uint32_t)zc_get_le(place, 4);
	word = (word & keep_mask) | bits;
	zc_put_le(place, word, 4);
}

/*
 * Writes the distance of a call into its auipc and jalr.
 *
 * Values referenced: [RVPSABI] "Relocations", R_RISCV_CALL_PLT: the distance is split into the
 * upper 20 bits for the auipc, rounded so that the lower 12 bits can be added as a signed number
 * by the jalr.
 */
static int
rv_patch_call(
	struct as_ctx *ctx,
	unsigned char *place,
	int64_t value)
{
	int64_t upper;
	int64_t lower;

	/* The distance must be reachable by an auipc and a jalr. */
	upper = rv_shift_down12(value + 0x800);
	lower = value - upper * 4096;
	if (upper < -524288 || upper > 524287) {
		zc_error(as_diag(ctx), as_location(ctx), "call target out of range");
		return -1;
	}

	/* The auipc takes the upper part and the jalr the lower part. */
	rv_replace_bits(place, 0xFFFU, rv_pack_u(0, 0, upper) & 0xFFFFF000U);
	rv_replace_bits(place + 4, 0xFFFFFU, rv_pack_i(0, 0, 0, 0, lower) & 0xFFF00000U);

	/* Succeeded: both words are patched. */
	return 0;
}

/*
 * Writes a data word of the relocation types R_RISCV_32, R_RISCV_64 and R_RISCV_32_PCREL after a range check.
 */
static int
rv_patch_data(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	unsigned size;

	/* The size the type writes. */
	size = 4;
	if (fixup->reloc_type == ZC_R_RISCV_64)
		size = 8;
	if (fixup->size != size) {
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u does not fit a field of %u bytes", (unsigned)fixup->reloc_type, fixup->size);
		return -1;
	}

	/* An absolute 32-bit value is read as signed or as unsigned; a distance only as signed. */
	if (fixup->reloc_type == ZC_R_RISCV_32) {
		if (value < -2147483647 - 1 || value > RV_UINT32_MAX) {
			zc_error(as_diag(ctx), as_location(ctx), "value %ld does not fit in 4 bytes", (long)value);
			return -1;
		}
	}
	if (fixup->reloc_type == ZC_R_RISCV_32_PCREL) {
		if (value < -2147483647 - 1 || value > 2147483647) {
			zc_error(as_diag(ctx), as_location(ctx), "value %ld does not fit in 4 bytes", (long)value);
			return -1;
		}
	}

	/* Writes the value, least significant byte first. */
	zc_put_le(place, (uint64_t)value, size);

	/* Succeeded: the data field is written. */
	return 0;
}

/*
 * Writes the immediate field of one instruction for a relocation type whose value is known.
 *
 * Values referenced: [RVPSABI] "Relocations": BRANCH (S + A - P into the B immediate), JAL (the J
 * immediate), HI20 and TPREL_HI20 (the upper part of S + A, rounded, into the U immediate), LO12_I
 * and TPREL_LO12_I (the lower 12 bits into the I immediate), LO12_S and TPREL_LO12_S (into the S
 * immediate), TPREL_ADD (no field).
 */
static int
rv_patch_field(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	int64_t upper;

	/* An instruction field is one word. */
	if (fixup->size != 4) {
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u does not fit a field of %u bytes", (unsigned)fixup->reloc_type, fixup->size);
		return -1;
	}

	/* Decides by the relocation type. */
	switch (fixup->reloc_type) {
	case ZC_R_RISCV_BRANCH:
		if ((value & 1) != 0) {
			zc_error(as_diag(ctx), as_location(ctx), "branch target is not even");
			return -1;
		}
		if (value < -4096 || value > 4094) {
			zc_error(as_diag(ctx), as_location(ctx), "branch out of range");
			return -1;
		}
		rv_replace_bits(place, 0x01FFF07FU, rv_pack_b(0, 0, 0, value) & 0xFE000F80U);
		break;

	case ZC_R_RISCV_JAL:
		if ((value & 1) != 0) {
			zc_error(as_diag(ctx), as_location(ctx), "jump target is not even");
			return -1;
		}
		if (value < -1048576 || value > 1048574) {
			zc_error(as_diag(ctx), as_location(ctx), "jump out of range");
			return -1;
		}
		rv_replace_bits(place, 0xFFFU, rv_pack_j(0, value) & 0xFFFFF000U);
		break;

	case ZC_R_RISCV_HI20:
	case ZC_R_RISCV_TPREL_HI20:
		if (value < -2147483647 - 1 || value > RV_UINT32_MAX) {
			zc_error(as_diag(ctx), as_location(ctx), "value out of range of the upper 20 bits");
			return -1;
		}
		upper = rv_shift_down12(value + 0x800);
		rv_replace_bits(place, 0xFFFU, rv_pack_u(0, 0, upper) & 0xFFFFF000U);
		break;

	case ZC_R_RISCV_LO12_I:
	case ZC_R_RISCV_TPREL_LO12_I:
		rv_replace_bits(place, 0xFFFFFU, rv_pack_i(0, 0, 0, 0, rv_low12(value)) & 0xFFF00000U);
		break;

	case ZC_R_RISCV_LO12_S:
	case ZC_R_RISCV_TPREL_LO12_S:
		rv_replace_bits(place, 0x01FFF07FU, rv_pack_s(0, 0, 0, 0, rv_low12(value)) & 0xFE000F80U);
		break;

	case ZC_R_RISCV_TPREL_ADD:
		/* The marker has no field of its own. */
		break;

	case ZC_R_RISCV_PCREL_HI20:
	case ZC_R_RISCV_PCREL_LO12_I:
	case ZC_R_RISCV_PCREL_LO12_S:
	case ZC_R_RISCV_GOT_HI20:
	case ZC_R_RISCV_TLS_GOT_HI20:
	case ZC_R_RISCV_TLS_GD_HI20:
		/* These are computed by the linker from an address that only it knows. */
		zc_error(as_diag(ctx), as_location(ctx), "relocation needs a symbol");
		return -1;

	default:
		zc_internal_error(__FILE__, __LINE__, "a relocation type the riscv64 assembler never produces");
		return -1;
	}

	/* Succeeded: the field is written. */
	return 0;
}

/*
 * Reads the argument of .option: the names that are accepted and ignored because no relaxation and no compression is
 * done, and because every instruction the encoder knows is accepted whatever extensions arch names.  When the
 * architecture has no compressed instructions, rvc and an arch item that adds them are refused.
 */
static int
rv_directive_option(
	struct as_ctx *ctx,
	struct as_lexer *lex)
{
	static const char *const accepted[] = {
		"push", "pop", "norelax", "relax", "rvc", "norvc", "pic", "nopic", "arch", NULL
	};
	struct as_token token;
	char name[RV_NAME_MAX];
	unsigned index;
	unsigned flags;
	uint64_t stack;
	int64_t depth;
	int different;
	int known;
	int status;
	int no_compressed;
	int reads_arch;
	int adds;
	int sign;
	int norvc;

	/* The name of the option. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME || token.length >= sizeof(name)) {
		zc_error(as_diag(ctx), as_location(ctx), "expected an option name");
		return -1;
	}
	memcpy(name, token.text, token.length);
	name[token.length] = '\0';

	/* Only the options that have no effect here are accepted. */
	known = 0;
	for (index = 0;
	     accepted[index] != NULL;
	     index++) {
		different = strcmp(name, accepted[index]);
		if (different == 0)
			known = 1;
	}
	if (!known) {
		zc_error(as_diag(ctx), as_location(ctx), "unsupported option '%s'", name);
		return -1;
	}

	/* Without compressed instructions, rvc and the items of arch are judged. */
	flags = as_text_flags(ctx);
	no_compressed = 0;
	if ((flags & AS_TEXT_NO_COMPRESSED) != 0)
		no_compressed = 1;
	different = strcmp(name, "rvc");
	if (different == 0) {
		if (no_compressed != 0) {
			zc_error(as_diag(ctx), as_location(ctx), "compressed instructions are not allowed by the architecture");
			return -1;
		}
		as_set_state(ctx, RV_STATE_NORVC, 0);
	}
	different = strcmp(name, "norvc");
	if (different == 0)
		as_set_state(ctx, RV_STATE_NORVC, 1);
	different = strcmp(name, "push");
	if (different == 0) {
		depth = as_get_state(ctx, RV_STATE_OPT_DEPTH);
		if (depth >= RV_OPTION_STACK_MAX) {
			zc_error(as_diag(ctx), as_location(ctx), "too many nested .option push directives");
			return -1;
		}
		stack = (uint64_t)as_get_state(ctx, RV_STATE_OPT_STACK);
		norvc = as_get_state(ctx, RV_STATE_NORVC) != 0;
		if (norvc != 0)
			stack |= ((uint64_t)1U << depth);
		else
			stack &= ~((uint64_t)1U << depth);
		as_set_state(ctx, RV_STATE_OPT_STACK, (int64_t)stack);
		as_set_state(ctx, RV_STATE_OPT_DEPTH, depth + 1);
	}
	different = strcmp(name, "pop");
	if (different == 0) {
		depth = as_get_state(ctx, RV_STATE_OPT_DEPTH);
		if (depth > 0) {
			depth--;
			stack = (uint64_t)as_get_state(ctx, RV_STATE_OPT_STACK);
			norvc = (int)((stack >> depth) & 1U);
			as_set_state(ctx, RV_STATE_OPT_DEPTH, depth);
			as_set_state(ctx, RV_STATE_NORVC, norvc);
		}
	}
	different = strcmp(name, "arch");
	reads_arch = 0;
	if (different == 0)
		reads_arch = no_compressed;

	/* Reads the rest of the statement, noting the + or - before each item of arch. */
	sign = 0;
	for (;;) {
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind == AS_TOK_END)
			break;
		if (reads_arch == 0)
			continue;

		/* A sign belongs to the next name, a comma ends the item. */
		if (token.kind == AS_TOK_PUNCT) {
			sign = 0;
			if (token.punct == '+' || token.punct == '-')
				sign = token.punct;
			continue;
		}

		/* A name that adds compressed instructions is refused. */
		if (token.kind == AS_TOK_NAME) {
			adds = rv_arch_item_adds_c(token.text, token.length, sign);
			if (adds != 0) {
				zc_error(as_diag(ctx), as_location(ctx), "compressed instructions are not allowed by the architecture");
				return -1;
			}
		}
		sign = 0;
	}

	/* Succeeded: the option is accepted and ignored. */
	return 0;
}

/*
 * Tells whether an item of .option arch adds compressed instructions: an
 * extension added with "+" that is c or starts with zc, or a full ISA string
 * (which starts with rv) that includes one: 1 or 0.
 */
static int
rv_arch_item_adds_c(
	const char *text,
	size_t length,
	int sign)
{
	size_t position;
	int has_c;

	/* "-" takes an extension away. */
	if (sign == '-')
		return 0;

	/* "+" adds one extension. */
	if (sign == '+') {
		has_c = rv_extension_at(text, length, 0);
		return has_c;
	}

	/* A full ISA string: rv, the width, the base letter, the single letters, then the multi-letter names. */
	if (length < 3 ||
	    text[0] != 'r' ||
	    text[1] != 'v')
		return 0;
	position = 2;
	while (position < length && text[position] >= '0' && text[position] <= '9')
		position++;
	position++;

	/* The single letters, with their versions, up to the first multi-letter name. */
	while (position < length &&
	       text[position] != 'z' &&
	       text[position] != 's' &&
	       text[position] != 'x' &&
	       text[position] != '_') {
		if (text[position] == 'c')
			return 1;
		position++;
	}

	/* Each name after that, at the start and after each "_", which may also be a single letter with its version. */
	while (position < length) {
		has_c = rv_extension_at(text, length, position);
		if (has_c != 0)
			return 1;
		while (position < length && text[position] != '_')
			position++;
		position++;
	}

	/* No compressed instruction is named. */
	return 0;
}

/* Tells whether the extension name at position is c (with or without a version) or starts with zc: 1 or 0. */
static int
rv_extension_at(
	const char *text,
	size_t length,
	size_t position)
{
	/* The single letter c, alone or followed by its version. */
	if (position < length && text[position] == 'c') {
		if (position + 1 == length)
			return 1;
		if (text[position + 1] >= '0' && text[position + 1] <= '9')
			return 1;
		if (text[position + 1] == '_')
			return 1;
	}

	/* The multi-letter extensions of compressed instructions. */
	if (position + 1 < length &&
	    text[position] == 'z' &&
	    text[position + 1] == 'c')
		return 1;

	/* Another extension. */
	return 0;
}
