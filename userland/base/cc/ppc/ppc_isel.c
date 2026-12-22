/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The instruction selection the two PowerPC targets share: the integer
 * instructions of at most the word size, loads and stores, branches and
 * switches, constants, floating-point arithmetic and comparisons, the
 * atomics of a byte, a halfword, a word and a doubleword (the barriers of
 * each memory order and the reservation loops), and the description of each
 * MIR instruction the allocator reads.
 *
 * The word size (4 or 8) comes from the variant in struct ppc_isel; what
 * differs between the two CPUs (the calling convention, the way a symbol is
 * reached, 64-bit integers in pairs) is selected in p32_isel.c and
 * p64_isel.c.  Operands are written destination first, in the order of the
 * assembly text.  A compare is made in cr0 (cr1 for floating point) and a
 * conditional branch reads it.
 *
 * The values of narrow integers (8 and 16 bits) and, on the 64-bit CPU, of
 * 32-bit integers keep undefined upper bits; every operation that looks at
 * them extends first, and a comparison, a division or a shift of a 32-bit
 * value uses the word form of the instruction.  A register operand has the
 * size 4 or 8 of the value in it (never 1 or 2); the size of an access is
 * in the memory operand.
 *
 * The shapes of the MIR instructions that need a word of explanation:
 *   RLWINM d, a, sh, (mb << 8 | me)        the five fields packed in four operands
 *   RLDICL d, a, sh, mb      RLDICR d, a, sh, me
 *   CMP, CMPL a, b           CMPI, CMPLI a, imm      (no destination: they write cr0)
 *   SETCC d, crfield, cond   BC crfield, cond, block
 *   LOAD d, mem              STORE mem, s            (the access size is the mem's)
 *   ADDI d, mem              the address of a frame slot or of base + disp
 *   BL symbol, packed        BCTRL packed            packed = argument GPRs | argument FPRs << 4 | bytes of the parameter area << 8 (the frame layout reads the last)
 *   BLR mask                 mask = r3 (1) | r4 (2) | f1 (4) | f2 (8) | ... | f8 (512) are read by the return
 *   JMP_TABLE index, table   followed by one JT_TARGET block for each entry
 *   FADD, FSUB, FMUL, FDIV d, a, b       size 4 is the single form (fadds), size 8 the double form
 *   FNEG d, a    FMR d, a    FRSP d, a   FCTIWZ d, a     (FMR to a size 8 d from a size 4 a extends)
 *   FCMPU a, b               (no destination: it writes cr1)
 *   CROR bt, ba, bb          bit numbers of the whole condition register: cr1 less 4, greater 5, equal 6, unordered 7
 *   LFS d, mem    LFD d, mem    STFS mem, s    STFD mem, s
 *   SYNC, LWSYNC, ISYNC      barriers, no operand (the 32-bit CPU never has LWSYNC)
 *   ATOMIC_RMW_LOOP op | size << 8      a reservation loop of fixed registers: r3 address, r4 operand, r5 old value, r6 to r8 and cr0 destroyed
 *   CMPXCHG_LOOP size        a reservation loop of fixed registers: r3 address, r4 expected, r5 new, r6 value found, r7, r8 and cr0 destroyed
 * The immediate of LI, LIS, ADDI, ADDIS, SUBFIC, MULLI and CMPI is signed
 * 16 bits; that of ORI, ORIS, XORI, XORIS, ANDI_DOT and CMPLI is unsigned
 * 16 bits.  LIS and ADDIS take the high half as a signed 16-bit number.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"
/*
 * The range of a signed 16-bit immediate field.
 */
#define PPC_IMM16_MIN			(-32768)
#define PPC_IMM16_MAX			32767

/*
 * A switch with a span of values this large or larger is never a jump table.
 */
#define PPC_JUMP_TABLE_LIMIT		65536U

/*
 * The largest block that a copy or a fill writes inline, in bytes.
 */
#define PPC_INLINE_COPY_LIMIT		32U

/*
 * The parameter area a call with arguments reserves on the 64-bit CPU, in bytes.
 */
#define PPC_CALL_AREA_BYTES		64U

/*
 * The registers a CR field, the link register, the count register and the
 * carry of the fixed-point exception register are, as lists the allocation
 * reads through struct cg_operand_info.
 */
static const cg_reg ppc_cr0_list[] = { PPC_CR0, CG_REG_NONE };
static const cg_reg ppc_cr1_list[] = { PPC_CR1, CG_REG_NONE };
static const cg_reg ppc_cr6_list[] = { PPC_CR6, CG_REG_NONE };
static const cg_reg ppc_lr_list[] = { PPC_LR, CG_REG_NONE };
static const cg_reg ppc_ctr_list[] = { PPC_CTR, CG_REG_NONE };
static const cg_reg ppc_xer_list[] = { PPC_XER, CG_REG_NONE };

/*
 * The fixed registers of the two reservation loops.  The read-modify-write loop reads the address in r3 and the
 * operand in r4, leaves the old value in r5 and destroys r6, r7, r8 and cr0.  The compare-and-exchange loop reads
 * the address in r3, the expected value in r4 and the new value in r5, leaves the value it found in r6 and destroys
 * r7, r8 and cr0.  r0, r11 and r12 are not allocated, so the expansion may use them without saying so.
 */
static const cg_reg ppc_rmw_uses[] = { PPC_R3, PPC_R4, CG_REG_NONE };
static const cg_reg ppc_rmw_results[] = { PPC_R5, CG_REG_NONE };
static const cg_reg ppc_rmw_clobbers[] = { PPC_R6, PPC_R7, PPC_R8, PPC_CR0, CG_REG_NONE };
static const cg_reg ppc_cmpxchg_uses[] = { PPC_R3, PPC_R4, PPC_R5, CG_REG_NONE };
static const cg_reg ppc_cmpxchg_results[] = { PPC_R6, CG_REG_NONE };
static const cg_reg ppc_cmpxchg_clobbers[] = { PPC_R7, PPC_R8, PPC_CR0, CG_REG_NONE };

/*
 * The registers a call destroys: r0, r3 to r12, f0 to f13, the CR fields
 * cr0, cr1 and cr5 to cr7, the link, count and exception registers.
 *
 * Values referenced: [PPCABI] 3 "Registers" and [ELFV2] 2.2.1.1 Table 2.19 (r14 to r31, f14 to
 * f31 and cr2 to cr4 belong to the caller; the rest are volatile).
 */
static const cg_reg ppc_call_clobbers[] = {
	PPC_R0, PPC_R3, PPC_R4, PPC_R5, PPC_R6, PPC_R7, PPC_R8, PPC_R9, PPC_R10, PPC_R11, PPC_R12,
	PPC_F0, PPC_F1, PPC_F2, PPC_F3, PPC_F4, PPC_F5, PPC_F6, PPC_F7, PPC_F8, PPC_F9, PPC_F10, PPC_F11, PPC_F12, PPC_F13,
	PPC_CR0, PPC_CR1, PPC_CR5, PPC_CR6, PPC_CR7, PPC_LR, PPC_CTR, PPC_XER,
	CG_REG_NONE
};

/*
 * The registers a call may write as its result: r3 and r4, and f1 to f8 (the
 * 64-bit CPU returns a homogeneous aggregate of up to eight floating members
 * in them).
 */
static const cg_reg ppc_call_results[] = {
	PPC_R3, PPC_R4, PPC_F1, PPC_F2, PPC_F3, PPC_F4, PPC_F5, PPC_F6, PPC_F7, PPC_F8, CG_REG_NONE
};

/*
 * The argument registers: r3 to r10 and f1 to f13.
 */
static const cg_reg ppc_gpr_arguments[8] = {
	PPC_R3, PPC_R4, PPC_R5, PPC_R6, PPC_R7, PPC_R8, PPC_R9, PPC_R10
};

static const cg_reg ppc_fpr_arguments[13] = {
	PPC_F1, PPC_F2, PPC_F3, PPC_F4, PPC_F5, PPC_F6, PPC_F7, PPC_F8, PPC_F9, PPC_F10, PPC_F11, PPC_F12, PPC_F13
};

/*
 * The implicit uses of a call, by whether it is indirect (the count register
 * is read too), the count of general (0..8) and of floating (0..13) argument
 * registers its arguments use, each CG_REG_NONE-terminated.  Filled once by
 * ppc_init_tables.
 */
static cg_reg ppc_call_uses[2][9][14][23];

/*
 * The implicit uses of a return, by the mask of r3 (1), r4 (2) and f1 to f8
 * (4 << 0 to 4 << 7), each terminated.  Filled once by ppc_init_tables.
 */
static cg_reg ppc_return_uses[1024][11];

/*
 * Whether ppc_init_tables has filled the two tables above.  They depend on
 * nothing else, so whoever fills them first fills the same values.
 */
static int ppc_tables_ready;

/*
 * The values a conditional branch tests: the condition of an IR comparison
 * (enum ir_cond from IR_EQ to IR_UGE) as the bit of the CR field it reads.
 *
 * Values referenced: [PEM32] 8 "Condition Register" (the bits of a CR field are LT, GT, EQ, SO);
 * a branch on "greater or equal" is a branch when LT is clear.
 */
static const unsigned char ppc_condition_of[10] = {
	PPC_CC_EQ, PPC_CC_NE, PPC_CC_LT, PPC_CC_LE, PPC_CC_GT, PPC_CC_GE,
	PPC_CC_LT, PPC_CC_LE, PPC_CC_GT, PPC_CC_GE
};

/*
 * The condition of an IR comparison with its two operands swapped.
 */
static const unsigned char ppc_swapped_condition[10] = {
	IR_EQ, IR_NE, IR_SGT, IR_SGE, IR_SLT, IR_SLE, IR_UGT, IR_UGE, IR_ULT, IR_ULE
};

/*
 * The bit of cr1 a floating comparison tests, by the condition (enum ir_cond
 * from IR_FEQ to IR_FGE).  A less-or-equal and a greater-or-equal test the
 * equal bit, into which PPC_CROR has put "less or equal" and "greater or
 * equal"; a not-equal is true when the equal bit is clear, which holds for an
 * unordered pair too.
 *
 * Values referenced: [PEM32] 8 "Floating-Point Compare Unordered Instruction" (fcmpu sets exactly one
 * of the four bits of the field: less, greater, equal, unordered).
 */
static const unsigned char ppc_float_condition_of[6] = {
	PPC_CC_EQ, PPC_CC_NE, PPC_CC_LT, PPC_CC_EQ, PPC_CC_GT, PPC_CC_EQ
};

/*
 * The bit numbers of the less, greater and equal bits of cr1 in the whole
 * condition register, the operands of PPC_CROR.
 */
#define PPC_CR1_LESS		4
#define PPC_CR1_GREATER		5
#define PPC_CR1_EQUAL		6

static void ppc_init_tables(void);
static struct cg_inst *ppc_append(struct ppc_isel *isel, uint32_t opcode, unsigned operand_count);
static struct cg_operand ppc_reg(cg_reg reg, unsigned size);
static struct cg_operand ppc_imm(int64_t value);
static void ppc_emit1(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first);
static void ppc_emit2(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static void ppc_emit3(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static void ppc_emit4(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third, struct cg_operand fourth);
static void ppc_emit_rr(struct ppc_isel *isel, uint32_t opcode, cg_reg dest, cg_reg source, unsigned size);
static void ppc_emit_rrr(struct ppc_isel *isel, uint32_t opcode, cg_reg dest, cg_reg left, cg_reg right, unsigned size);
static void ppc_emit_rri(struct ppc_isel *isel, uint32_t opcode, cg_reg dest, cg_reg source, int64_t immediate, unsigned size);
static void ppc_emit_rlwinm(struct ppc_isel *isel, cg_reg dest, cg_reg source, unsigned shift, unsigned first, unsigned last);
static cg_reg ppc_new_gpr(struct ppc_isel *isel);
static uint32_t ppc_ir_block(const struct ppc_isel *isel, uint32_t block);
static unsigned ppc_type_bits(enum ir_type type);
static unsigned ppc_value_size(enum ir_type type);
static int64_t ppc_sext(uint64_t value, unsigned bits);
static uint64_t ppc_zext(uint64_t value, unsigned bits);
static int64_t ppc_sext16(int64_t value);
static int ppc_mask32(uint32_t mask, unsigned *first, unsigned *last);
static void ppc_check_integer(const struct ppc_isel *isel, enum ir_type type);
static cg_reg ppc_vreg(const struct ppc_isel *isel, ir_vreg vreg);
static cg_reg ppc_result(const struct ppc_isel *isel, const struct ir_inst *inst);
static cg_reg ppc_value(struct ppc_isel *isel, const struct ir_operand *operand, enum ir_type type);
static cg_reg ppc_extend(struct ppc_isel *isel, cg_reg source, enum ir_type type, int is_signed);
static void ppc_load_constant(struct ppc_isel *isel, cg_reg dest, int64_t value, unsigned size);
static int ppc_split_immediate(int64_t value, unsigned size, int64_t *high, int64_t *low);
static void ppc_add_immediate(struct ppc_isel *isel, cg_reg dest, cg_reg source, int64_t value, unsigned size);
static void ppc_lower_copy(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_constant(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_add_sub(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_mul(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_logic(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_logic_immediate(struct ppc_isel *isel, const struct ir_inst *inst, cg_reg dest, cg_reg left, uint64_t bits);
static void ppc_lower_and_immediate(struct ppc_isel *isel, cg_reg dest, cg_reg left, uint64_t bits, enum ir_type type);
static void ppc_lower_division(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_shift(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_unary(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_icmp(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_convert(struct ppc_isel *isel, const struct ir_inst *inst);
static struct cg_operand ppc_memory(struct ppc_isel *isel, const struct ir_operand *address, int64_t offset, unsigned size, int doubleword_form, uint64_t extent);
static cg_reg ppc_address_register(struct ppc_isel *isel, const struct ir_operand *address);
static void ppc_lower_load(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_store(struct ppc_isel *isel, const struct ir_inst *inst);
static unsigned ppc_piece_size(const struct ppc_isel *isel, uint64_t remaining, unsigned align);
static void ppc_lower_memcpy(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_memset(struct ppc_isel *isel, const struct ir_inst *inst);
static cg_reg ppc_fill_pattern(struct ppc_isel *isel, const struct ir_operand *byte, unsigned piece);
static void ppc_runtime_call(struct ppc_isel *isel, const char *name, cg_reg first, cg_reg second, uint64_t size);
static unsigned ppc_compare_condition(const struct ir_inst *inst);
static unsigned ppc_float_condition(const struct ir_inst *inst);
static cg_reg ppc_float_operand(const struct ppc_isel *isel, const struct ir_operand *operand);
static void ppc_lower_float_arith(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_float_compare(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_float_constant(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_return(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_conditional_branch(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_switch_table(struct ppc_isel *isel, const struct ir_inst *inst, cg_reg value);
static void ppc_lower_switch_chain(struct ppc_isel *isel, const struct ir_inst *inst, cg_reg value);
static void ppc_compare_constant(struct ppc_isel *isel, cg_reg value, uint64_t bits, enum ir_type type);
static void ppc_emit_barrier(struct ppc_isel *isel, uint32_t opcode);
static void ppc_barrier_before(struct ppc_isel *isel, enum ir_memory_order order);
static void ppc_barrier_after(struct ppc_isel *isel, enum ir_memory_order order);
static unsigned ppc_atomic_size(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_atomic_load(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_atomic_store(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_atomic_rmw(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_cmpxchg(struct ppc_isel *isel, const struct ir_inst *inst);
static void ppc_lower_fence(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Reports the register operands and the properties of one MIR instruction.
 *
 * An immediate or memory operand has a flag of 0 here; the base and the
 * index of a memory operand are always read.  A comparison has no
 * destination: it writes cr0 (cr1 for floating point), which the branch or
 * the set that follows reads.
 */
void
ppc_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	unsigned position;
	unsigned packed;
	unsigned general_count;
	unsigned float_count;

	/* Fills the implicit-use tables first, so that a call described before any lowering is complete. */
	ppc_init_tables();

	/* Starts from an instruction that reads nothing, writes nothing and fixes nothing. */
	memset(info, 0, sizeof(*info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info->tied[position] = -1;

	/* Describes the instruction by its opcode. */
	switch (inst->opcode) {
	case PPC_ADD:
	case PPC_SUBF:
	case PPC_MULL:
	case PPC_MULHWU:
	case PPC_DIVS:
	case PPC_DIVU:
	case PPC_AND:
	case PPC_ANDC:
	case PPC_OR:
	case PPC_XOR:
	case PPC_NOR:
	case PPC_SL:
	case PPC_SR:
	case PPC_FADD:
	case PPC_FSUB:
	case PPC_FMUL:
	case PPC_FDIV:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->flags[2] = CG_USE;
		break;

	case PPC_ADDC:
	case PPC_SUBFC:
	case PPC_SRA:
		/* These write the carry of the exception register. */
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->flags[2] = CG_USE;
		info->implicit_defs = ppc_xer_list;
		break;

	case PPC_ADDE:
	case PPC_SUBFE:
		/* These read the carry and write it. */
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->flags[2] = CG_USE;
		info->implicit_uses = ppc_xer_list;
		info->implicit_defs = ppc_xer_list;
		break;

	case PPC_ADDZE:
	case PPC_SUBFZE:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->implicit_uses = ppc_xer_list;
		info->implicit_defs = ppc_xer_list;
		break;

	case PPC_SUBFIC:
	case PPC_SRAI:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->implicit_defs = ppc_xer_list;
		break;

	case PPC_ADDI:
	case PPC_ADDIS:
	case PPC_MULLI:
	case PPC_ORI:
	case PPC_ORIS:
	case PPC_XORI:
	case PPC_XORIS:
	case PPC_RLWINM:
	case PPC_RLDICL:
	case PPC_RLDICR:
	case PPC_NEG:
	case PPC_EXTSB:
	case PPC_EXTSH:
	case PPC_EXTSW:
	case PPC_FNEG:
	case PPC_FABS:
	case PPC_FRSP:
	case PPC_FCTIWZ:
	case PPC_FCTIDZ:
	case PPC_FCFID:
		/* A register second operand is read; the form that takes a memory operand reads its base. */
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		break;

	case PPC_ANDI_DOT:
		/* The record form writes cr0. */
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->implicit_defs = ppc_cr0_list;
		break;

	case PPC_RLWIMI:
		/* The destination keeps the bits outside the mask, so it is read as well. */
		info->flags[0] = CG_USE | CG_DEF;
		info->flags[1] = CG_USE;
		break;

	case PPC_MR:
	case PPC_FMR:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;

		/* A move between two registers is a copy that may be dropped when both sides share a register. */
		if (inst->op[0].kind == CG_OPD_REG && inst->op[1].kind == CG_OPD_REG)
			info->is_copy = 1;
		break;

	case PPC_LI:
	case PPC_LIS:
	case PPC_ALLOCA_ADDR:
		info->flags[0] = CG_DEF;
		break;

	case PPC_MFLR:
		info->flags[0] = CG_DEF;
		info->implicit_uses = ppc_lr_list;
		break;

	case PPC_GOT_BASE:
		/* The global offset table pointer is made in r30 (the operand names it), and the call that finds the place overwrites the link register. */
		info->flags[0] = CG_DEF;
		info->implicit_defs = ppc_lr_list;
		break;

	case PPC_PCREL_ADDR:
		/* The address is made in the destination by the same call, which overwrites the link register. */
		info->flags[0] = CG_DEF;
		info->implicit_defs = ppc_lr_list;
		break;

	case PPC_MTLR:
		info->flags[0] = CG_USE;
		info->implicit_defs = ppc_lr_list;
		break;

	case PPC_MTCTR:
		info->flags[0] = CG_USE;
		info->implicit_defs = ppc_ctr_list;
		break;

	case PPC_CMP:
	case PPC_CMPL:
		info->flags[0] = CG_USE;
		info->flags[1] = CG_USE;
		info->implicit_defs = ppc_cr0_list;
		break;

	case PPC_CMPI:
	case PPC_CMPLI:
		info->flags[0] = CG_USE;
		info->implicit_defs = ppc_cr0_list;
		break;

	case PPC_FCMPU:
		/* A floating compare writes cr1. */
		info->flags[0] = CG_USE;
		info->flags[1] = CG_USE;
		info->implicit_defs = ppc_cr1_list;
		break;

	case PPC_CROR:
		/* The three operands are bit numbers of cr1, which the instruction reads and writes. */
		info->implicit_uses = ppc_cr1_list;
		info->implicit_defs = ppc_cr1_list;
		break;

	case PPC_SETCC:
		/* The set reads the CR field its second operand names. */
		info->flags[0] = CG_DEF;
		info->implicit_uses = ppc_cr0_list;
		if (inst->op[1].u.imm == 1)
			info->implicit_uses = ppc_cr1_list;
		break;

	case PPC_LOAD:
	case PPC_LOADX:
	case PPC_LFS:
	case PPC_LFD:
	case PPC_LWARX:
	case PPC_LDARX:
		info->flags[0] = CG_DEF;
		break;

	case PPC_STORE:
	case PPC_STOREX:
	case PPC_STU:
	case PPC_STFS:
	case PPC_STFD:
		info->flags[1] = CG_USE;
		break;

	case PPC_STWCX:
	case PPC_STDCX:
		/* A store conditional reports its success in cr0. */
		info->flags[1] = CG_USE;
		info->implicit_defs = ppc_cr0_list;
		break;

	case PPC_B:
	case PPC_JT_TARGET:
		info->is_terminator = 1;
		break;

	case PPC_BC:
		/* The branch reads the CR field its first operand names. */
		info->implicit_uses = ppc_cr0_list;
		if (inst->op[0].u.imm == 1)
			info->implicit_uses = ppc_cr1_list;

		info->is_terminator = 1;
		break;

	case PPC_BCTR:
		info->implicit_uses = ppc_ctr_list;
		info->is_terminator = 1;
		break;

	case PPC_JMP_TABLE:
		/* The index is read; the jump sequence may use its register. */
		info->flags[0] = CG_USE;
		info->is_terminator = 1;
		break;

	case PPC_BLR:
		/* The result registers named by the mask are read by the return. */
		info->implicit_uses = ppc_return_uses[(unsigned)inst->op[0].u.imm & 1023U];
		info->is_terminator = 1;
		break;

	case PPC_BL:
	case PPC_BCTRL:
		/* The packed operand says which argument registers the call reads. */
		if (inst->opcode == PPC_BL)
			packed = (unsigned)inst->op[1].u.imm;
		else
			packed = (unsigned)inst->op[0].u.imm;

		general_count = packed & 15U;
		float_count = (packed >> 4) & 15U;
		if (general_count > 8)
			zc_internal_error(__FILE__, __LINE__, "call with more than eight general argument registers");

		if (float_count > 13)
			zc_internal_error(__FILE__, __LINE__, "call with more than thirteen floating argument registers");

		info->clobbers = ppc_call_clobbers;
		info->implicit_defs = ppc_call_results;
		info->is_call = 1;
		if (inst->opcode == PPC_BL)
			info->implicit_uses = ppc_call_uses[0][general_count][float_count];
		else
			info->implicit_uses = ppc_call_uses[1][general_count][float_count];
		break;

	case PPC_ATOMIC_RMW_LOOP:
		/* The loop works in fixed registers; its text is fixed by the pseudo-instruction. */
		info->implicit_uses = ppc_rmw_uses;
		info->implicit_defs = ppc_rmw_results;
		info->clobbers = ppc_rmw_clobbers;
		break;

	case PPC_CMPXCHG_LOOP:
		info->implicit_uses = ppc_cmpxchg_uses;
		info->implicit_defs = ppc_cmpxchg_results;
		info->clobbers = ppc_cmpxchg_clobbers;
		break;

	case PPC_CR6_SET:
	case PPC_CR6_CLEAR:
		/* The variable-argument marker is a write of cr6. */
		info->implicit_defs = ppc_cr6_list;
		break;

	case PPC_TOC_RESTORE:
	case PPC_NOP_AFTER_CALL:
	case PPC_SYNC:
	case PPC_LWSYNC:
	case PPC_ISYNC:
	case PPC_TRAP:
		/* No register is named. */
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "unknown MIR opcode");
		break;
	}
}

/*
 * Appends the blocks one terminator can reach.
 */
void
ppc_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	uint32_t *slot;

	/* A jump and a jump-table entry reach their target. */
	if (terminator->opcode == PPC_B || terminator->opcode == PPC_JT_TARGET) {
		slot = zc_vec_push(succs);
		*slot = terminator->op[0].u.block;
		return;
	}

	/* A conditional branch reaches its target; the jump after it reaches the other. */
	if (terminator->opcode == PPC_BC) {
		slot = zc_vec_push(succs);
		*slot = terminator->op[2].u.block;
		return;
	}

	/* The jump through the count register and the return reach nothing themselves: the entries after a table jump name the targets. */
	if (terminator->opcode == PPC_JMP_TABLE || terminator->opcode == PPC_BCTR || terminator->opcode == PPC_BLR)
		return;

	/* Any other instruction is not a terminator. */
	zc_internal_error(__FILE__, __LINE__, "successors of an instruction that is not a terminator");
}

/*
 * Lowers an integer instruction of at most the word size.
 *
 * The operations are a copy or a constant of an integer, add, subtract,
 * multiply, divide, remainder, and, or, xor, the three shifts, negate, not,
 * a comparison and the three integer conversions.  A comparison writes cr0
 * and then, unless the caller has put this very instruction in
 * isel->fused_compare because the conditional branch right after it is the
 * only reader of its result, sets the result register from cr0.
 */
void
ppc_isel_word_op(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_COPY:
		ppc_lower_copy(isel, inst);
		break;

	case IR_CONST:
		ppc_lower_constant(isel, inst);
		break;

	case IR_ADD:
	case IR_SUB:
		ppc_lower_add_sub(isel, inst);
		break;

	case IR_MUL:
		ppc_lower_mul(isel, inst);
		break;

	case IR_AND:
	case IR_OR:
	case IR_XOR:
		ppc_lower_logic(isel, inst);
		break;

	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
		ppc_lower_division(isel, inst);
		break;

	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		ppc_lower_shift(isel, inst);
		break;

	case IR_NEG:
	case IR_NOT:
		ppc_lower_unary(isel, inst);
		break;

	case IR_ICMP:
		ppc_lower_icmp(isel, inst);
		break;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
		ppc_lower_convert(isel, inst);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operation that is not a word operation");
		break;
	}
}

/*
 * Lowers a load, a store, or a copy or a fill of a block of memory.
 *
 * The address is a register, a frame slot folded in through
 * isel->folded_address, a constant or a symbol (through isel->symbol_address).
 * A block of at most 32 bytes is copied or filled by loads and stores of the
 * widest size its alignment allows; a larger one calls memcpy or memset.
 */
void
ppc_isel_load_store(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_LOAD:
		ppc_lower_load(isel, inst);
		break;

	case IR_STORE:
		ppc_lower_store(isel, inst);
		break;

	case IR_MEMCPY:
		ppc_lower_memcpy(isel, inst);
		break;

	case IR_MEMSET:
		ppc_lower_memset(isel, inst);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operation that is not a memory operation");
		break;
	}
}

/*
 * Lowers a branch, conditional or not, an unreachable marker and the return.
 *
 * A conditional branch on a comparison that isel->fused_compare holds
 * branches on the CR field the comparison wrote; any other condition is
 * compared with zero first.  The caller clears isel->fused_compare after
 * the branch has been lowered; this function does it.
 */
void
ppc_isel_branch(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_BR:
		ppc_emit1(isel, PPC_B, cg_opd_block(ppc_ir_block(isel, inst->a[0].u.block)));
		break;

	case IR_CBR:
		ppc_lower_conditional_branch(isel, inst);
		break;

	case IR_UNREACHABLE:
		/* An unreachable block ends in a jump to itself, since a block needs a terminator, after the trap when there is one. */
		if ((inst->flags & IR_FLAG_TRAP) != 0)
			ppc_append(isel, PPC_TRAP, 0);

		ppc_emit1(isel, PPC_B, cg_opd_block(isel->current));
		break;

	case IR_RET:
		ppc_lower_return(isel, inst);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operation that is not a branch");
		break;
	}
}

/*
 * Lowers a switch as a jump table or a chain of compares.
 *
 * Four or more cases that are close together are a table indexed by the
 * value less the first case, after a range check that sends everything else
 * to the default; any other switch is a chain of compares, each in a block
 * of its own.  A 64-bit value on the 32-bit CPU is not handled here.
 */
void
ppc_isel_switch(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_switch *table;
	cg_reg value;
	uint64_t mask;
	uint64_t wanted;
	uint64_t span;
	uint32_t target;
	unsigned bits;
	unsigned number;

	table = inst->switch_table;
	ppc_check_integer(isel, inst->type);
	bits = ppc_type_bits(inst->type);
	mask = ppc_zext(~(uint64_t)0, bits);

	/* A switch on a constant goes to the one block that matches. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		wanted = inst->a[0].u.imm & mask;
		target = table->default_block;
		for (number = 0;
		     number < table->case_count;
		     number++) {
			if (table->cases[number].value == wanted)
				target = table->cases[number].block;
		}

		ppc_emit1(isel, PPC_B, cg_opd_block(ppc_ir_block(isel, target)));
		return;
	}

	/* A narrow value is zero-extended once, so that the compares and the index see only its own bits. */
	value = ppc_value(isel, &inst->a[0], inst->type);
	value = ppc_extend(isel, value, inst->type, 0);

	/* Many cases that are close together are a table indexed by the value. */
	if (table->case_count >= 4) {
		span = table->cases[table->case_count - 1].value - table->cases[0].value;
		if (span < PPC_JUMP_TABLE_LIMIT && span + 1 <= 3 * (uint64_t)table->case_count) {
			ppc_lower_switch_table(isel, inst, value);
			return;
		}
	}

	/* Any other switch is a chain of compares. */
	ppc_lower_switch_chain(isel, inst, value);
}

/*
 * Makes a virtual register of the general class hold an integer constant.
 *
 * The constant is 0 to 5 instructions by its value: one for a value of 16
 * bits, two for 32 bits, and up to five for 64 bits (size 8, 64-bit CPU
 * only).  A constant of size 4 is the sign extension of its low 32 bits.
 */
cg_reg
ppc_isel_constant(
	struct ppc_isel *isel,
	uint64_t value,
	unsigned size)
{
	cg_reg reg;

	/* A 64-bit constant has no register on the 32-bit CPU. */
	if (size != 4 && size != 8)
		zc_internal_error(__FILE__, __LINE__, "constant of a size that is no word");

	if (size == 8 && isel->variant.word != 8)
		zc_internal_error(__FILE__, __LINE__, "64-bit constant on the 32-bit CPU");

	/* Writes the constant into a new register. */
	reg = ppc_new_gpr(isel);
	ppc_load_constant(isel, reg, (int64_t)value, size);

	/* Succeeded: the register that holds the constant. */
	return reg;
}

/*
 * Lowers a floating-point arithmetic, comparison, negation, extension or
 * truncation instruction, and a floating constant.
 *
 * A floating register holds a binary32 value as the double that equals it,
 * so an extension is a register move and a truncation rounds.  The result of
 * a binary32 operation is rounded to binary32 by the single-precision form
 * of the instruction: a register operand of size 4 is the single form, of
 * size 8 the double form.  A comparison writes cr1 (FCMPU); when the branch
 * after it is the only reader, the caller has put it in isel->fused_compare
 * and the branch reads cr1, else a set makes the 0 or 1.  A less-or-equal
 * and a greater-or-equal first copy "less or equal" into the equal bit of
 * cr1 (CROR on the absolute bit numbers 4 less, 5 greater, 6 equal, 7
 * unordered), since a compare of a number with a NaN sets the unordered bit
 * alone and the two conditions are false then.
 */
void
ppc_isel_fp_op(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	/* Only binary32 and binary64 have registers (the CPU's lowering refuses the others before it gets here). */
	if (inst->type != IR_F32 && inst->type != IR_F64)
		zc_internal_error(__FILE__, __LINE__, "floating operation on a type that has no register");

	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_CONST:
		ppc_lower_float_constant(isel, inst);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
	case IR_FPEXT:
	case IR_FPTRUNC:
		ppc_lower_float_arith(isel, inst);
		break;

	case IR_FCMP:
		ppc_lower_float_compare(isel, inst);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operation that is not a floating operation");
		break;
	}
}

/*
 * Lowers an atomic load, an atomic store, an atomic read-modify-write, a
 * compare-and-exchange or a fence.
 *
 * A load and a store of one to eight bytes are single accesses (an aligned
 * access is single-copy atomic) with the barriers their memory order needs.
 * A read-modify-write and a compare-and-exchange of a word or a doubleword
 * are one pseudo-instruction that the text writer expands to a loop of a
 * load-and-reserve and a store-conditional in fixed registers, so that no
 * spill code can come between the two and lose the reservation; the barriers
 * go around it.  The 64-bit CPU orders with lwsync where it can, and with a
 * sync for the sequentially consistent cases; the 32-bit CPU has no lwsync
 * (the bit it is made of is reserved there) and uses sync for every barrier.
 * An access that follows a load-and-reserve loop is ordered by isync.
 *
 * Values referenced: [PEM64] 8 "sync" (L = 1 is lwsync) and D.4 (the forms of
 * a lock's acquire and release), [PEM32] 8 "lwarx" and "stwcx." and E.
 */
void
ppc_isel_atomic(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_ATOMIC_LOAD:
		ppc_lower_atomic_load(isel, inst);
		break;

	case IR_ATOMIC_STORE:
		ppc_lower_atomic_store(isel, inst);
		break;

	case IR_ATOMIC_RMW:
		ppc_lower_atomic_rmw(isel, inst);
		break;

	case IR_CMPXCHG:
		ppc_lower_cmpxchg(isel, inst);
		break;

	case IR_FENCE:
		ppc_lower_fence(isel, inst);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operation that is not an atomic operation");
		break;
	}
}

/* Fills the implicit-use tables of calls and returns. */
static void
ppc_init_tables(void)
{
	unsigned indirect;
	unsigned general_count;
	unsigned float_count;
	unsigned number;
	unsigned count;
	unsigned mask;

	/* The tables hold the same values whoever fills them, so one fill serves the whole run. */
	if (ppc_tables_ready)
		return;

	/* A call reads the first general and floating argument registers its arguments use, and an indirect one the count register. */
	for (indirect = 0;
	     indirect < 2;
	     indirect++) {
		for (general_count = 0;
		     general_count <= 8;
		     general_count++) {
			for (float_count = 0;
			     float_count <= 13;
			     float_count++) {
				count = 0;
				for (number = 0;
				     number < general_count;
				     number++) {
					ppc_call_uses[indirect][general_count][float_count][count] = ppc_gpr_arguments[number];
					count++;
				}

				for (number = 0;
				     number < float_count;
				     number++) {
					ppc_call_uses[indirect][general_count][float_count][count] = ppc_fpr_arguments[number];
					count++;
				}

				if (indirect != 0) {
					ppc_call_uses[indirect][general_count][float_count][count] = PPC_CTR;
					count++;
				}

				ppc_call_uses[indirect][general_count][float_count][count] = CG_REG_NONE;
			}
		}
	}

	/* A return reads the result registers its mask names. */
	for (mask = 0;
	     mask < 1024;
	     mask++) {
		count = 0;
		if ((mask & 1U) != 0) {
			ppc_return_uses[mask][count] = PPC_R3;
			count++;
		}

		if ((mask & 2U) != 0) {
			ppc_return_uses[mask][count] = PPC_R4;
			count++;
		}

		for (number = 0;
		     number < 8;
		     number++) {
			if ((mask & (4U << number)) != 0) {
				ppc_return_uses[mask][count] = PPC_F1 + number;
				count++;
			}
		}

		ppc_return_uses[mask][count] = CG_REG_NONE;
	}

	ppc_tables_ready = 1;
}

/* Appends an empty instruction to the block being lowered. */
static struct cg_inst *
ppc_append(
	struct ppc_isel *isel,
	uint32_t opcode,
	unsigned operand_count)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, opcode, operand_count, NULL);

	/* Succeeded: the instruction, whose operands the caller fills. */
	return inst;
}

/* Returns a register operand of size bytes. */
static struct cg_operand
ppc_reg(
	cg_reg reg,
	unsigned size)
{
	struct cg_operand operand;

	operand = cg_opd_reg(reg, size);

	/* Succeeded: the operand. */
	return operand;
}

/* Returns an immediate operand. */
static struct cg_operand
ppc_imm(
	int64_t value)
{
	struct cg_operand operand;

	operand = cg_opd_imm(value, 8);

	/* Succeeded: the operand. */
	return operand;
}

/* Appends an instruction of one operand. */
static void
ppc_emit1(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operand. */
	inst = ppc_append(isel, opcode, 1);
	inst->op[0] = first;
}

/* Appends an instruction of two operands. */
static void
ppc_emit2(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = ppc_append(isel, opcode, 2);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands. */
static void
ppc_emit3(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = ppc_append(isel, opcode, 3);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends an instruction of four operands. */
static void
ppc_emit4(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third,
	struct cg_operand fourth)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = ppc_append(isel, opcode, 4);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
	inst->op[3] = fourth;
}

/* Appends an instruction of a destination and a source register. */
static void
ppc_emit_rr(
	struct ppc_isel *isel,
	uint32_t opcode,
	cg_reg dest,
	cg_reg source,
	unsigned size)
{
	ppc_emit2(isel, opcode, ppc_reg(dest, size), ppc_reg(source, size));
}

/* Appends an instruction of a destination and two source registers. */
static void
ppc_emit_rrr(
	struct ppc_isel *isel,
	uint32_t opcode,
	cg_reg dest,
	cg_reg left,
	cg_reg right,
	unsigned size)
{
	ppc_emit3(isel, opcode, ppc_reg(dest, size), ppc_reg(left, size), ppc_reg(right, size));
}

/* Appends an instruction of a destination and a source register and an immediate. */
static void
ppc_emit_rri(
	struct ppc_isel *isel,
	uint32_t opcode,
	cg_reg dest,
	cg_reg source,
	int64_t immediate,
	unsigned size)
{
	ppc_emit3(isel, opcode, ppc_reg(dest, size), ppc_reg(source, size), ppc_imm(immediate));
}

/* Appends a rotate-and-mask of a word: the mask bits from first to last (counted from the most significant bit) are packed in one operand. */
static void
ppc_emit_rlwinm(
	struct ppc_isel *isel,
	cg_reg dest,
	cg_reg source,
	unsigned shift,
	unsigned first,
	unsigned last)
{
	ppc_emit4(isel, PPC_RLWINM, ppc_reg(dest, 4), ppc_reg(source, 4), ppc_imm((int64_t)shift), ppc_imm((int64_t)((first << 8) | last)));
}

/* Returns a new virtual register of the general class. */
static cg_reg
ppc_new_gpr(
	struct ppc_isel *isel)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, PPC_CLASS_GPR);

	/* Succeeded: the new register. */
	return reg;
}

/* Returns the machine block of an IR block. */
static uint32_t
ppc_ir_block(
	const struct ppc_isel *isel,
	uint32_t block)
{
	/* The entry block comes first, so every IR block moves up by the base. */
	return block + isel->block_base;
}

/* Returns the width of an integer type in bits. */
static unsigned
ppc_type_bits(
	enum ir_type type)
{
	unsigned size;

	size = ir_type_size(type);

	/* Succeeded: the width. */
	return size * 8;
}

/* Returns the size of the register that holds a value of an integer type: 4, or 8 for a 64-bit integer. */
static unsigned
ppc_value_size(
	enum ir_type type)
{
	if (type == IR_I64)
		return 8;

	/* A narrow integer lives in a word. */
	return 4;
}

/* Returns the low bits of a value as a signed number. */
static int64_t
ppc_sext(
	uint64_t value,
	unsigned bits)
{
	uint64_t sign;
	uint64_t low;

	/* A full-width value is its own signed form. */
	if (bits >= 64)
		return (int64_t)value;

	/* Takes the low bits and subtracts twice the sign bit when it is set. */
	sign = (uint64_t)1 << (bits - 1);
	low = value & (((uint64_t)1 << bits) - 1);
	if ((low & sign) != 0)
		return (int64_t)low - (int64_t)((uint64_t)1 << bits);

	/* Succeeded: a non-negative value. */
	return (int64_t)low;
}

/* Returns the low bits of a value as an unsigned number. */
static uint64_t
ppc_zext(
	uint64_t value,
	unsigned bits)
{
	/* A full-width value is its own unsigned form. */
	if (bits >= 64)
		return value;

	/* Succeeded: the bits below the width. */
	return value & (((uint64_t)1 << bits) - 1);
}

/* Returns the low 16 bits of a value as a signed number. */
static int64_t
ppc_sext16(
	int64_t value)
{
	int64_t low;

	/* The residue modulo 65536, moved to the signed range. */
	low = (int64_t)((uint64_t)value & 0xffffU);
	if (low >= 32768)
		low -= 65536;

	/* Succeeded: the signed low half. */
	return low;
}

/*
 * Finds the rotate-and-mask fields of a 32-bit mask: the bits first to last,
 * counted from the most significant bit and wrapping when first is above
 * last.  Returns 1 when the mask is one run of ones (cyclically), else 0.
 */
static int
ppc_mask32(
	uint32_t mask,
	unsigned *first,
	unsigned *last)
{
	uint32_t inverse;
	uint32_t run;
	unsigned low;
	unsigned high;

	/* A mask of no bit or of every bit has no fields. */
	if (mask == 0 || mask == 0xffffffffU)
		return 0;

	/* A run of ones that does not wrap: the bits low to high, counted from the least significant bit. */
	low = 0;
	while ((mask & ((uint32_t)1 << low)) == 0)
		low++;

	run = mask >> low;
	if ((run & (run + 1)) == 0) {
		high = low;
		while (high < 31 && (mask & ((uint32_t)1 << (high + 1))) != 0)
			high++;

		*first = 31 - high;
		*last = 31 - low;
		return 1;
	}

	/* A run that wraps is a run of zeros in the inverse. */
	inverse = ~mask;
	low = 0;
	while ((inverse & ((uint32_t)1 << low)) == 0)
		low++;

	run = inverse >> low;
	if ((run & (run + 1)) != 0)
		return 0;

	high = low;
	while (high < 31 && (inverse & ((uint32_t)1 << (high + 1))) != 0)
		high++;

	*first = 32 - low;
	*last = 30 - high;

	/* Succeeded: a wrapping run. */
	return 1;
}

/* Refuses an integer type that this lowering has no register for: a floating type, or a 64-bit integer on the 32-bit CPU (which is a pair). */
static void
ppc_check_integer(
	const struct ppc_isel *isel,
	enum ir_type type)
{
	if (!ir_type_is_int(type))
		zc_internal_error(__FILE__, __LINE__, "value that is not an integer");

	if (type == IR_I64 && isel->variant.word != 8)
		zc_internal_error(__FILE__, __LINE__, "64-bit integer in the 32-bit word path");
}

/* Returns the register of an IR register. */
static cg_reg
ppc_vreg(
	const struct ppc_isel *isel,
	ir_vreg vreg)
{
	cg_reg reg;

	/* A pair, or a value that lives in memory, has no single register. */
	reg = isel->vreg_map[vreg];
	if (reg == CG_REG_NONE)
		zc_internal_error(__FILE__, __LINE__, "value that has no register");

	/* Succeeded: the register. */
	return reg;
}

/* Returns the register an instruction's result goes to. */
static cg_reg
ppc_result(
	const struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg reg;

	/* An instruction without a result is a broken call. */
	if (inst->result == 0)
		zc_internal_error(__FILE__, __LINE__, "instruction without a result");

	reg = ppc_vreg(isel, inst->result);

	/* Succeeded: the result register. */
	return reg;
}

/*
 * Returns a register that holds the value of an operand of an integer type:
 * the register of an IR register, a new register with a constant (the
 * low bits of the immediate, sign-extended), or one with the address of a
 * symbol.
 */
static cg_reg
ppc_value(
	struct ppc_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	cg_reg reg;
	unsigned size;

	/* Takes the value by what the operand is. */
	switch (operand->kind) {
	case IR_OPD_VREG:
		reg = ppc_vreg(isel, operand->u.vreg);
		break;

	case IR_OPD_IMM:
		/* A constant is its low bits, as a signed value of the type. */
		size = ppc_value_size(type);
		if (ir_type_is_float(type))
			zc_internal_error(__FILE__, __LINE__, "floating immediate");

		reg = ppc_new_gpr(isel);
		ppc_load_constant(isel, reg, ppc_sext(operand->u.imm, ppc_type_bits(type)), size);
		break;

	case IR_OPD_GLOBAL:
		/* The address of a symbol is made by the CPU's own code. */
		if (isel->symbol_address == NULL)
			zc_internal_error(__FILE__, __LINE__, "symbol operand without a way to make its address");

		reg = ppc_new_gpr(isel);
		isel->symbol_address(isel, reg, operand->u.global.symbol, operand->u.global.offset);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no value");
		reg = CG_REG_NONE;
		break;
	}

	/* Succeeded: the register. */
	return reg;
}

/*
 * Returns a register that holds the value of a narrow integer extended to a
 * word; a type of 32 or 64 bits is returned as it is.
 */
static cg_reg
ppc_extend(
	struct ppc_isel *isel,
	cg_reg source,
	enum ir_type type,
	int is_signed)
{
	cg_reg dest;
	unsigned bits;

	/* A word needs no extension. */
	bits = ppc_type_bits(type);
	if (bits >= 32)
		return source;

	/* The sign or zero extension of the low byte or half. */
	dest = ppc_new_gpr(isel);
	if (is_signed) {
		if (bits == 8)
			ppc_emit_rr(isel, PPC_EXTSB, dest, source, 4);
		else
			ppc_emit_rr(isel, PPC_EXTSH, dest, source, 4);
	} else {
		ppc_emit_rlwinm(isel, dest, source, 0, 32 - bits, 31);
	}

	/* Succeeded: the extended value. */
	return dest;
}

/*
 * Makes dest hold a constant of size 4 or 8 bytes: a value of 16 bits is one
 * li, one of 32 bits lis and ori, and a larger one (64-bit CPU) the high
 * word, a shift of 32 and the low word.  A constant of size 4 is the sign
 * extension of its low 32 bits.
 */
static void
ppc_load_constant(
	struct ppc_isel *isel,
	cg_reg dest,
	int64_t value,
	unsigned size)
{
	uint64_t bits;
	uint32_t high_word;
	uint32_t low_word;
	unsigned word;

	/* A word constant is the sign extension of its low 32 bits. */
	if (size == 4)
		value = ppc_sext((uint64_t)value, 32);

	/* A value of 16 signed bits is one load immediate. */
	if (value >= PPC_IMM16_MIN && value <= PPC_IMM16_MAX) {
		ppc_emit2(isel, PPC_LI, ppc_reg(dest, size), ppc_imm(value));
		return;
	}

	/* A value of 32 signed bits is its high half shifted, then its low half or-ed in. */
	bits = (uint64_t)value;
	if (value >= -((int64_t)1 << 31) && value <= (((int64_t)1 << 31) - 1)) {
		ppc_emit2(isel, PPC_LIS, ppc_reg(dest, size), ppc_imm(ppc_sext16((int64_t)((bits >> 16) & 0xffffU))));
		if ((bits & 0xffffU) != 0)
			ppc_emit3(isel, PPC_ORI, ppc_reg(dest, size), ppc_reg(dest, size), ppc_imm((int64_t)(bits & 0xffffU)));

		return;
	}

	/* A value of 32 unsigned bits with the top bit set is made as a negative one and cleared above. */
	word = 8;
	high_word = (uint32_t)(bits >> 32);
	low_word = (uint32_t)(bits & 0xffffffffU);
	if (high_word == 0) {
		ppc_emit2(isel, PPC_LIS, ppc_reg(dest, word), ppc_imm(ppc_sext16((int64_t)(low_word >> 16))));
		if ((low_word & 0xffffU) != 0)
			ppc_emit3(isel, PPC_ORI, ppc_reg(dest, word), ppc_reg(dest, word), ppc_imm((int64_t)(low_word & 0xffffU)));

		ppc_emit4(isel, PPC_RLDICL, ppc_reg(dest, word), ppc_reg(dest, word), ppc_imm(0), ppc_imm(32));
		return;
	}

	/* Any other 64-bit value is the high word, shifted left by 32, with the two halves of the low word or-ed in. */
	ppc_load_constant(isel, dest, ppc_sext(high_word, 32), 8);
	ppc_emit4(isel, PPC_RLDICR, ppc_reg(dest, word), ppc_reg(dest, word), ppc_imm(32), ppc_imm(31));
	if ((low_word >> 16) != 0)
		ppc_emit3(isel, PPC_ORIS, ppc_reg(dest, word), ppc_reg(dest, word), ppc_imm((int64_t)(low_word >> 16)));

	if ((low_word & 0xffffU) != 0)
		ppc_emit3(isel, PPC_ORI, ppc_reg(dest, word), ppc_reg(dest, word), ppc_imm((int64_t)(low_word & 0xffffU)));
}

/*
 * Splits a value into the high half of an addis and the low half of an addi:
 * 1 when the two halves add up to the value.  A value of size 4 is taken
 * modulo 2^32, so every value splits; a 64-bit value splits when it fits the
 * two signed halves.
 */
static int
ppc_split_immediate(
	int64_t value,
	unsigned size,
	int64_t *high,
	int64_t *low)
{
	int64_t rest;

	/* A word value is only its low 32 bits. */
	if (size == 4)
		value = ppc_sext((uint64_t)value, 32);

	*low = ppc_sext16(value);
	rest = (int64_t)((uint64_t)value - (uint64_t)*low);
	*high = rest / 65536;

	/* A word wraps around the top, so the high half is only the low 16 bits of the quotient. */
	if (size == 4) {
		*high = ppc_sext16(*high);
		return 1;
	}

	/* A 64-bit value splits only when the high half fits 16 signed bits. */
	if (*high >= PPC_IMM16_MIN && *high <= PPC_IMM16_MAX)
		return 1;

	/* Succeeded: no split. */
	return 0;
}

/*
 * Writes dest = source + value of size 4 or 8: one addi, an addis and an
 * addi, or the constant in a register and an add.  A value of 0 is a move.
 */
static void
ppc_add_immediate(
	struct ppc_isel *isel,
	cg_reg dest,
	cg_reg source,
	int64_t value,
	unsigned size)
{
	cg_reg constant;
	cg_reg middle;
	int64_t high;
	int64_t low;
	int split;

	/* A word value is only its low 32 bits. */
	if (size == 4)
		value = ppc_sext((uint64_t)value, 32);

	/* Adding nothing is a copy. */
	if (value == 0) {
		ppc_emit_rr(isel, PPC_MR, dest, source, size);
		return;
	}

	/* A value of 16 signed bits is one addi. */
	if (value >= PPC_IMM16_MIN && value <= PPC_IMM16_MAX) {
		ppc_emit_rri(isel, PPC_ADDI, dest, source, value, size);
		return;
	}

	/* A value of two halves is an addis and an addi (or the addis alone). */
	split = ppc_split_immediate(value, size, &high, &low);
	if (split) {
		if (low == 0) {
			ppc_emit_rri(isel, PPC_ADDIS, dest, source, high, size);
			return;
		}

		middle = ppc_new_gpr(isel);
		ppc_emit_rri(isel, PPC_ADDIS, middle, source, high, size);
		ppc_emit_rri(isel, PPC_ADDI, dest, middle, low, size);
		return;
	}

	/* Any other value is made in a register first. */
	constant = ppc_new_gpr(isel);
	ppc_load_constant(isel, constant, value, size);
	ppc_emit_rrr(isel, PPC_ADD, dest, source, constant, size);
}

/* Lowers the copy of an integer: a register, a constant or the address of a symbol. */
static void
ppc_lower_copy(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg dest;
	cg_reg source;
	unsigned size;

	ppc_check_integer(isel, inst->type);
	dest = ppc_result(isel, inst);
	size = ppc_value_size(inst->type);

	/* Takes the source by what the operand is. */
	switch (inst->a[0].kind) {
	case IR_OPD_VREG:
		source = ppc_vreg(isel, inst->a[0].u.vreg);
		ppc_emit_rr(isel, PPC_MR, dest, source, size);
		break;

	case IR_OPD_IMM:
		ppc_load_constant(isel, dest, ppc_sext(inst->a[0].u.imm, ppc_type_bits(inst->type)), size);
		break;

	case IR_OPD_GLOBAL:
		/* The address of a symbol is made by the CPU's own code. */
		if (isel->symbol_address == NULL)
			zc_internal_error(__FILE__, __LINE__, "symbol operand without a way to make its address");

		isel->symbol_address(isel, dest, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "copy of an operand that is no value");
		break;
	}
}

/* Lowers an integer constant. */
static void
ppc_lower_constant(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg dest;

	ppc_check_integer(isel, inst->type);
	dest = ppc_result(isel, inst);

	/* The constant is the low bits of the immediate, as a signed value of the type. */
	ppc_load_constant(isel, dest, ppc_sext(inst->imm_low, ppc_type_bits(inst->type)), ppc_value_size(inst->type));
}

/* Lowers an add or a subtract: two registers, or a register and a constant. */
static void
ppc_lower_add_sub(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_operand *first;
	const struct ir_operand *second;
	cg_reg dest;
	cg_reg left;
	cg_reg right;
	cg_reg constant;
	int64_t value;
	unsigned size;
	unsigned bits;

	ppc_check_integer(isel, inst->type);
	dest = ppc_result(isel, inst);
	size = ppc_value_size(inst->type);
	bits = ppc_type_bits(inst->type);
	first = &inst->a[0];
	second = &inst->a[1];

	/* A constant second operand is added, or its negative is. */
	if (second->kind == IR_OPD_IMM) {
		left = ppc_value(isel, first, inst->type);
		value = ppc_sext(second->u.imm, bits);
		if (inst->op == IR_SUB)
			value = (int64_t)((uint64_t)0 - (uint64_t)value);

		ppc_add_immediate(isel, dest, left, value, size);
		return;
	}

	/* A constant first operand of an add is added to the other; of a subtract, it is subtracted from. */
	if (first->kind == IR_OPD_IMM) {
		right = ppc_value(isel, second, inst->type);
		value = ppc_sext(first->u.imm, bits);
		if (inst->op == IR_ADD) {
			ppc_add_immediate(isel, dest, right, value, size);
			return;
		}

		if (value >= PPC_IMM16_MIN && value <= PPC_IMM16_MAX) {
			ppc_emit_rri(isel, PPC_SUBFIC, dest, right, value, size);
			return;
		}

		constant = ppc_new_gpr(isel);
		ppc_load_constant(isel, constant, value, size);
		ppc_emit_rrr(isel, PPC_SUBF, dest, right, constant, size);
		return;
	}

	/* Two registers: subf takes the subtrahend first. */
	left = ppc_value(isel, first, inst->type);
	right = ppc_value(isel, second, inst->type);
	if (inst->op == IR_ADD)
		ppc_emit_rrr(isel, PPC_ADD, dest, left, right, size);
	else
		ppc_emit_rrr(isel, PPC_SUBF, dest, right, left, size);
}

/* Lowers a multiply: a constant of 16 signed bits is an immediate, any other goes through a register. */
static void
ppc_lower_mul(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_operand *first;
	const struct ir_operand *second;
	const struct ir_operand *swap;
	cg_reg dest;
	cg_reg left;
	cg_reg right;
	int64_t value;
	unsigned size;

	ppc_check_integer(isel, inst->type);
	dest = ppc_result(isel, inst);
	size = ppc_value_size(inst->type);
	first = &inst->a[0];
	second = &inst->a[1];

	/* A multiply is the same either way round, so a constant goes second. */
	if (first->kind == IR_OPD_IMM && second->kind != IR_OPD_IMM) {
		swap = first;
		first = second;
		second = swap;
	}

	left = ppc_value(isel, first, inst->type);
	if (second->kind == IR_OPD_IMM) {
		value = ppc_sext(second->u.imm, ppc_type_bits(inst->type));
		if (value >= PPC_IMM16_MIN && value <= PPC_IMM16_MAX) {
			ppc_emit_rri(isel, PPC_MULLI, dest, left, value, size);
			return;
		}
	}

	right = ppc_value(isel, second, inst->type);
	ppc_emit_rrr(isel, PPC_MULL, dest, left, right, size);
}

/* Lowers an and, an or or an exclusive or. */
static void
ppc_lower_logic(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_operand *first;
	const struct ir_operand *second;
	const struct ir_operand *swap;
	cg_reg dest;
	cg_reg left;
	cg_reg right;
	uint32_t opcode;
	unsigned size;

	ppc_check_integer(isel, inst->type);
	dest = ppc_result(isel, inst);
	size = ppc_value_size(inst->type);
	first = &inst->a[0];
	second = &inst->a[1];

	/* The three are the same either way round, so a constant goes second. */
	if (first->kind == IR_OPD_IMM && second->kind != IR_OPD_IMM) {
		swap = first;
		first = second;
		second = swap;
	}

	/* A constant second operand has forms of its own. */
	left = ppc_value(isel, first, inst->type);
	if (second->kind == IR_OPD_IMM) {
		ppc_lower_logic_immediate(isel, inst, dest, left, second->u.imm);
		return;
	}

	/* Two registers. */
	right = ppc_value(isel, second, inst->type);
	opcode = PPC_AND;
	if (inst->op == IR_OR)
		opcode = PPC_OR;
	else if (inst->op == IR_XOR)
		opcode = PPC_XOR;

	ppc_emit_rrr(isel, opcode, dest, left, right, size);
}

/*
 * Lowers an and, an or or an exclusive or of a register with a constant:
 * the or and the exclusive or take an upper and a lower half of 16
 * unsigned bits, the and is a rotate-and-mask when the constant is one run
 * of ones, and anything larger is made in a register.
 */
static void
ppc_lower_logic_immediate(
	struct ppc_isel *isel,
	const struct ir_inst *inst,
	cg_reg dest,
	cg_reg left,
	uint64_t bits)
{
	cg_reg constant;
	cg_reg middle;
	uint64_t value;
	uint32_t opcode_low;
	uint32_t opcode_high;
	uint32_t opcode;
	unsigned size;

	size = ppc_value_size(inst->type);
	value = ppc_zext(bits, ppc_type_bits(inst->type));

	/* An and has its own forms. */
	if (inst->op == IR_AND) {
		ppc_lower_and_immediate(isel, dest, left, value, inst->type);
		return;
	}

	/* An or or an exclusive or with nothing is a copy. */
	if (value == 0) {
		ppc_emit_rr(isel, PPC_MR, dest, left, size);
		return;
	}

	/* A constant of 32 unsigned bits is the two halves, the high one first. */
	opcode_low = PPC_ORI;
	opcode_high = PPC_ORIS;
	opcode = PPC_OR;
	if (inst->op == IR_XOR) {
		opcode_low = PPC_XORI;
		opcode_high = PPC_XORIS;
		opcode = PPC_XOR;
	}

	if (value <= 0xffffffffU) {
		if ((value >> 16) == 0) {
			ppc_emit_rri(isel, opcode_low, dest, left, (int64_t)value, size);
			return;
		}

		if ((value & 0xffffU) == 0) {
			ppc_emit_rri(isel, opcode_high, dest, left, (int64_t)(value >> 16), size);
			return;
		}

		middle = ppc_new_gpr(isel);
		ppc_emit_rri(isel, opcode_high, middle, left, (int64_t)(value >> 16), size);
		ppc_emit_rri(isel, opcode_low, dest, middle, (int64_t)(value & 0xffffU), size);
		return;
	}

	/* A larger constant is made in a register. */
	constant = ppc_new_gpr(isel);
	ppc_load_constant(isel, constant, (int64_t)value, size);
	ppc_emit_rrr(isel, opcode, dest, left, constant, size);
}

/* Lowers an and of a register with the constant value (already cut to the type): a copy, zero, a rotate-and-mask of one run of ones, andi., or a register. */
static void
ppc_lower_and_immediate(
	struct ppc_isel *isel,
	cg_reg dest,
	cg_reg left,
	uint64_t bits,
	enum ir_type type)
{
	cg_reg constant;
	uint64_t everything;
	uint64_t inverse;
	unsigned width;
	unsigned size;
	unsigned first;
	unsigned last;
	unsigned count;
	int found;

	width = ppc_type_bits(type);
	size = ppc_value_size(type);
	everything = ppc_zext(~(uint64_t)0, width);

	/* All ones is a copy and no ones is zero. */
	if (bits == everything) {
		ppc_emit_rr(isel, PPC_MR, dest, left, size);
		return;
	}

	if (bits == 0) {
		ppc_emit2(isel, PPC_LI, ppc_reg(dest, size), ppc_imm(0));
		return;
	}

	/* A word constant that is one run of ones is a rotate by 0 with a mask. */
	if (width <= 32) {
		found = ppc_mask32((uint32_t)bits, &first, &last);
		if (found) {
			ppc_emit_rlwinm(isel, dest, left, 0, first, last);
			return;
		}
	}

	/* A doubleword constant of the low or of the high bits clears the other end. */
	if (width == 64) {
		if ((bits & (bits + 1)) == 0) {
			count = 0;
			while (count < 64 && (bits & ((uint64_t)1 << count)) != 0)
				count++;

			ppc_emit4(isel, PPC_RLDICL, ppc_reg(dest, 8), ppc_reg(left, 8), ppc_imm(0), ppc_imm((int64_t)(64 - count)));
			return;
		}

		inverse = ~bits;
		if ((inverse & (inverse + 1)) == 0) {
			count = 0;
			while (count < 64 && (inverse & ((uint64_t)1 << count)) != 0)
				count++;

			ppc_emit4(isel, PPC_RLDICR, ppc_reg(dest, 8), ppc_reg(left, 8), ppc_imm(0), ppc_imm((int64_t)(63 - count)));
			return;
		}
	}

	/* A constant of 16 unsigned bits is andi., which writes cr0. */
	if (bits <= 0xffffU) {
		ppc_emit_rri(isel, PPC_ANDI_DOT, dest, left, (int64_t)bits, size);
		return;
	}

	/* Any other constant is made in a register. */
	constant = ppc_new_gpr(isel);
	ppc_load_constant(isel, constant, ppc_sext(bits, width), size);
	ppc_emit_rrr(isel, PPC_AND, dest, left, constant, size);
}

/* Lowers a division or a remainder: the operands are extended to a word first; a remainder is the dividend less the quotient times the divisor. */
static void
ppc_lower_division(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg dest;
	cg_reg left;
	cg_reg right;
	cg_reg quotient;
	cg_reg product;
	uint32_t opcode;
	unsigned size;
	int is_signed;

	ppc_check_integer(isel, inst->type);
	dest = ppc_result(isel, inst);
	size = ppc_value_size(inst->type);
	is_signed = (inst->op == IR_SDIV || inst->op == IR_SREM);

	/* Both operands are in registers, extended by the signedness of the division. */
	left = ppc_value(isel, &inst->a[0], inst->type);
	right = ppc_value(isel, &inst->a[1], inst->type);
	left = ppc_extend(isel, left, inst->type, is_signed);
	right = ppc_extend(isel, right, inst->type, is_signed);
	opcode = PPC_DIVU;
	if (is_signed)
		opcode = PPC_DIVS;

	/* A quotient is one divide. */
	if (inst->op == IR_SDIV || inst->op == IR_UDIV) {
		ppc_emit_rrr(isel, opcode, dest, left, right, size);
		return;
	}

	/* A remainder: quotient, product with the divisor, and the difference. */
	quotient = ppc_new_gpr(isel);
	product = ppc_new_gpr(isel);
	ppc_emit_rrr(isel, opcode, quotient, left, right, size);
	ppc_emit_rrr(isel, PPC_MULL, product, quotient, right, size);
	ppc_emit_rrr(isel, PPC_SUBF, dest, product, left, size);
}

/*
 * Lowers a shift: a constant count is a rotate-and-mask (or an algebraic
 * shift), a register count the shift instruction.  A narrow value is
 * extended by the kind of the shift first, since the bits shifted in
 * come from above it.
 */
static void
ppc_lower_shift(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg dest;
	cg_reg value;
	cg_reg count;
	uint64_t number;
	uint32_t opcode;
	unsigned size;
	unsigned limit;

	ppc_check_integer(isel, inst->type);
	dest = ppc_result(isel, inst);
	size = ppc_value_size(inst->type);
	limit = size * 8;

	/* A right shift needs the bits above the narrow value to be the right ones. */
	value = ppc_value(isel, &inst->a[0], inst->type);
	if (inst->op == IR_LSHR)
		value = ppc_extend(isel, value, inst->type, 0);
	else if (inst->op == IR_ASHR)
		value = ppc_extend(isel, value, inst->type, 1);

	/* A register count is the shift instruction. */
	if (inst->a[1].kind != IR_OPD_IMM) {
		count = ppc_vreg(isel, inst->a[1].u.vreg);
		opcode = PPC_SL;
		if (inst->op == IR_LSHR)
			opcode = PPC_SR;
		else if (inst->op == IR_ASHR)
			opcode = PPC_SRA;

		ppc_emit_rrr(isel, opcode, dest, value, count, size);
		return;
	}

	/* A constant count of nothing is a copy. */
	number = ppc_zext(inst->a[1].u.imm, ppc_type_bits(inst->type));
	if (number == 0) {
		ppc_emit_rr(isel, PPC_MR, dest, value, size);
		return;
	}

	/* A count past the width is zero for a left or a logical right shift and the sign for an arithmetic one. */
	if (number >= limit) {
		if (inst->op == IR_ASHR) {
			ppc_emit_rri(isel, PPC_SRAI, dest, value, (int64_t)(limit - 1), size);
			return;
		}

		ppc_emit2(isel, PPC_LI, ppc_reg(dest, size), ppc_imm(0));
		return;
	}

	/* An arithmetic right shift is srawi or sradi. */
	if (inst->op == IR_ASHR) {
		ppc_emit_rri(isel, PPC_SRAI, dest, value, (int64_t)number, size);
		return;
	}

	/* The other two are a rotate with a mask: slwi n is rlwinm n,0,31-n and srwi n is rlwinm 32-n,n,31 (the doubleword forms likewise). */
	if (size == 4) {
		if (inst->op == IR_SHL)
			ppc_emit_rlwinm(isel, dest, value, (unsigned)number, 0, 31 - (unsigned)number);
		else
			ppc_emit_rlwinm(isel, dest, value, 32 - (unsigned)number, (unsigned)number, 31);

		return;
	}

	if (inst->op == IR_SHL)
		ppc_emit4(isel, PPC_RLDICR, ppc_reg(dest, 8), ppc_reg(value, 8), ppc_imm((int64_t)number), ppc_imm((int64_t)(63 - number)));
	else
		ppc_emit4(isel, PPC_RLDICL, ppc_reg(dest, 8), ppc_reg(value, 8), ppc_imm((int64_t)(64 - number)), ppc_imm((int64_t)number));
}

/* Lowers a negate or a not (nor of the value with itself). */
static void
ppc_lower_unary(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg dest;
	cg_reg source;
	unsigned size;

	ppc_check_integer(isel, inst->type);
	dest = ppc_result(isel, inst);
	size = ppc_value_size(inst->type);
	source = ppc_value(isel, &inst->a[0], inst->type);

	/* The negation is one instruction; the complement is a nor of the value with itself. */
	if (inst->op == IR_NEG)
		ppc_emit_rr(isel, PPC_NEG, dest, source, size);
	else
		ppc_emit_rrr(isel, PPC_NOR, dest, source, source, size);
}

/*
 * Returns the condition a comparison tests in cr0: the condition of the
 * instruction, or of the swapped one when the first operand is a constant and
 * the second is not (the constant must be second to be an immediate).
 */
static unsigned
ppc_compare_condition(
	const struct ir_inst *inst)
{
	unsigned cond;

	cond = (unsigned)inst->cond;
	if (inst->a[0].kind == IR_OPD_IMM && inst->a[1].kind != IR_OPD_IMM)
		cond = ppc_swapped_condition[cond];

	/* Succeeded: the bit of cr0 and its sense. */
	return ppc_condition_of[cond];
}

/*
 * Returns the condition a floating comparison tests in cr1.
 */
static unsigned
ppc_float_condition(
	const struct ir_inst *inst)
{
	unsigned cond;

	cond = (unsigned)inst->cond;
	if (cond < (unsigned)IR_FEQ || cond > (unsigned)IR_FGE)
		zc_internal_error(__FILE__, __LINE__, "floating comparison with an integer condition");

	/* Succeeded: the bit of cr1 and its sense. */
	return ppc_float_condition_of[cond - (unsigned)IR_FEQ];
}

/*
 * Returns the register of a floating operand, which is always a register.
 */
static cg_reg
ppc_float_operand(
	const struct ppc_isel *isel,
	const struct ir_operand *operand)
{
	cg_reg reg;

	if (operand->kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "floating operand that is no register");

	reg = ppc_vreg(isel, operand->u.vreg);

	/* Succeeded: the register. */
	return reg;
}

/*
 * Lowers the arithmetic, the negation and the two format changes of floating
 * point: one instruction each, of the single form for binary32.
 */
static void
ppc_lower_float_arith(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg dest;
	cg_reg left;
	cg_reg right;
	uint32_t opcode;
	unsigned size;

	dest = ppc_result(isel, inst);
	left = ppc_float_operand(isel, &inst->a[0]);
	size = ir_type_size(inst->type);

	/* An extension keeps the value, which the register already holds as a double. */
	if (inst->op == IR_FPEXT) {
		ppc_emit2(isel, PPC_FMR, ppc_reg(dest, 8), ppc_reg(left, 4));
		return;
	}

	/* A truncation rounds to binary32. */
	if (inst->op == IR_FPTRUNC) {
		ppc_emit2(isel, PPC_FRSP, ppc_reg(dest, 4), ppc_reg(left, 8));
		return;
	}

	/* A negation flips the sign bit and nothing else, for a NaN and a zero too. */
	if (inst->op == IR_FNEG) {
		ppc_emit_rr(isel, PPC_FNEG, dest, left, size);
		return;
	}

	/* The four operations take two registers. */
	right = ppc_float_operand(isel, &inst->a[1]);
	switch (inst->op) {
	case IR_FADD:
		opcode = PPC_FADD;
		break;

	case IR_FSUB:
		opcode = PPC_FSUB;
		break;

	case IR_FMUL:
		opcode = PPC_FMUL;
		break;

	default:
		opcode = PPC_FDIV;
		break;
	}

	ppc_emit_rrr(isel, opcode, dest, left, right, size);
}

/*
 * Lowers a floating comparison: the compare writes cr1, then a set makes the
 * 0 or 1 unless the branch after it reads cr1 itself.
 */
static void
ppc_lower_float_compare(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg left;
	cg_reg right;
	cg_reg dest;
	unsigned size;

	size = ir_type_size(inst->type);
	left = ppc_float_operand(isel, &inst->a[0]);
	right = ppc_float_operand(isel, &inst->a[1]);
	ppc_emit2(isel, PPC_FCMPU, ppc_reg(left, size), ppc_reg(right, size));

	/* The equal bit takes "less or equal" or "greater or equal"; both are false for an unordered pair. */
	if (inst->cond == IR_FLE)
		ppc_emit3(isel, PPC_CROR, ppc_imm(PPC_CR1_EQUAL), ppc_imm(PPC_CR1_LESS), ppc_imm(PPC_CR1_EQUAL));
	else if (inst->cond == IR_FGE)
		ppc_emit3(isel, PPC_CROR, ppc_imm(PPC_CR1_EQUAL), ppc_imm(PPC_CR1_GREATER), ppc_imm(PPC_CR1_EQUAL));

	/* A comparison that the branch after it reads has no value of its own. */
	if (isel->fused_compare == inst)
		return;

	/* The value is the bit of cr1 the condition tests. */
	dest = ppc_result(isel, inst);
	ppc_emit3(isel, PPC_SETCC, ppc_reg(dest, 4), ppc_imm(1), ppc_imm((int64_t)ppc_float_condition(inst)));
}

/*
 * Lowers a floating constant on the 32-bit CPU: its bits are made in general
 * registers, written to a temporary slot and read back into the floating
 * register (the code generator has no constant pool).  A binary64 constant is
 * two words, the high word first as in memory.  The 64-bit CPU makes its own
 * constants (a doubleword is one register there).
 */
static void
ppc_lower_float_constant(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg dest;
	cg_reg high;
	cg_reg low;
	uint32_t slot;
	uint64_t bits;

	if (isel->variant.word != 4)
		zc_internal_error(__FILE__, __LINE__, "floating constant made by the shared core on the 64-bit CPU");

	dest = ppc_result(isel, inst);
	bits = inst->imm_low;

	/* A binary32 constant is one word. */
	if (inst->type == IR_F32) {
		slot = cg_slot_new(isel->out, 4, 4);
		low = ppc_isel_constant(isel, bits & 0xffffffffU, 4);
		ppc_emit2(isel, PPC_STORE, cg_opd_slot(slot, 0, 4), ppc_reg(low, 4));
		ppc_emit2(isel, PPC_LFS, ppc_reg(dest, 4), cg_opd_slot(slot, 0, 4));
		return;
	}

	/* A binary64 constant is two words; equal words share one register. */
	slot = cg_slot_new(isel->out, 8, 8);
	high = ppc_isel_constant(isel, bits >> 32, 4);
	low = high;
	if ((bits & 0xffffffffU) != (bits >> 32))
		low = ppc_isel_constant(isel, bits & 0xffffffffU, 4);

	ppc_emit2(isel, PPC_STORE, cg_opd_slot(slot, 0, 4), ppc_reg(high, 4));
	ppc_emit2(isel, PPC_STORE, cg_opd_slot(slot, 4, 4), ppc_reg(low, 4));
	ppc_emit2(isel, PPC_LFD, ppc_reg(dest, 8), cg_opd_slot(slot, 0, 8));
}

/*
 * Compares a register that holds a value, zero-extended when it is narrow,
 * for equality with a constant: a signed immediate, an unsigned immediate,
 * or the constant in a register.
 */
static void
ppc_compare_constant(
	struct ppc_isel *isel,
	cg_reg value,
	uint64_t bits,
	enum ir_type type)
{
	cg_reg constant;
	int64_t signed_value;
	uint64_t unsigned_value;
	unsigned width;
	unsigned size;

	width = ppc_type_bits(type);
	size = ppc_value_size(type);
	signed_value = ppc_sext(bits, width);
	unsigned_value = ppc_zext(bits, width);

	/* A narrow value is zero-extended, so its constant is too. */
	if (width < 32) {
		ppc_emit2(isel, PPC_CMPLI, ppc_reg(value, size), ppc_imm((int64_t)unsigned_value));
		return;
	}

	/* A constant of 16 signed or unsigned bits is an immediate. */
	if (signed_value >= PPC_IMM16_MIN && signed_value <= PPC_IMM16_MAX) {
		ppc_emit2(isel, PPC_CMPI, ppc_reg(value, size), ppc_imm(signed_value));
		return;
	}

	if (unsigned_value <= 0xffffU) {
		ppc_emit2(isel, PPC_CMPLI, ppc_reg(value, size), ppc_imm((int64_t)unsigned_value));
		return;
	}

	/* Any other constant is made in a register. */
	constant = ppc_new_gpr(isel);
	ppc_load_constant(isel, constant, signed_value, size);
	ppc_emit2(isel, PPC_CMPL, ppc_reg(value, size), ppc_reg(constant, size));
}

/*
 * Lowers an integer comparison: the compare writes cr0, and unless the
 * comparison is fused with the branch after it, a set puts 0 or 1 in the
 * result.  A narrow value is extended by the signedness of the condition.
 */
static void
ppc_lower_icmp(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_operand *first;
	const struct ir_operand *second;
	const struct ir_operand *swap;
	cg_reg left;
	cg_reg right;
	cg_reg dest;
	uint32_t opcode;
	unsigned cond;
	unsigned size;
	unsigned width;
	int is_signed;
	int is_unsigned;
	int64_t signed_value;
	uint64_t unsigned_value;
	cg_reg constant;

	ppc_check_integer(isel, inst->type);
	size = ppc_value_size(inst->type);
	width = ppc_type_bits(inst->type);
	first = &inst->a[0];
	second = &inst->a[1];
	cond = (unsigned)inst->cond;

	/* A constant goes second, which swaps the sense of the condition. */
	if (first->kind == IR_OPD_IMM && second->kind != IR_OPD_IMM) {
		swap = first;
		first = second;
		second = swap;
		cond = ppc_swapped_condition[cond];
	}

	is_signed = (cond == IR_SLT || cond == IR_SLE || cond == IR_SGT || cond == IR_SGE);
	is_unsigned = (cond == IR_ULT || cond == IR_ULE || cond == IR_UGT || cond == IR_UGE);

	/* A narrow value is extended by the signedness of the condition (zero for an equality). */
	left = ppc_value(isel, first, inst->type);
	left = ppc_extend(isel, left, inst->type, is_signed);

	/* A constant second operand is an immediate when it fits. */
	if (second->kind == IR_OPD_IMM) {
		signed_value = ppc_sext(second->u.imm, width);
		unsigned_value = ppc_zext(second->u.imm, width);
		if (is_signed) {
			if (signed_value >= PPC_IMM16_MIN && signed_value <= PPC_IMM16_MAX) {
				ppc_emit2(isel, PPC_CMPI, ppc_reg(left, size), ppc_imm(signed_value));
			} else {
				constant = ppc_new_gpr(isel);
				ppc_load_constant(isel, constant, signed_value, size);
				ppc_emit2(isel, PPC_CMP, ppc_reg(left, size), ppc_reg(constant, size));
			}
		} else if (is_unsigned) {
			if (unsigned_value <= 0xffffU) {
				ppc_emit2(isel, PPC_CMPLI, ppc_reg(left, size), ppc_imm((int64_t)unsigned_value));
			} else {
				constant = ppc_new_gpr(isel);
				ppc_load_constant(isel, constant, ppc_sext(unsigned_value, width), size);
				ppc_emit2(isel, PPC_CMPL, ppc_reg(left, size), ppc_reg(constant, size));
			}
		} else {
			ppc_compare_constant(isel, left, second->u.imm, inst->type);
		}
	} else {
		/* Two registers. */
		right = ppc_value(isel, second, inst->type);
		right = ppc_extend(isel, right, inst->type, is_signed);
		opcode = PPC_CMPL;
		if (is_signed)
			opcode = PPC_CMP;

		ppc_emit2(isel, opcode, ppc_reg(left, size), ppc_reg(right, size));
	}

	/* A comparison that the branch after it reads has no value of its own. */
	if (isel->fused_compare == inst)
		return;

	/* The value is the bit of cr0 the condition tests. */
	dest = ppc_result(isel, inst);
	ppc_emit3(isel, PPC_SETCC, ppc_reg(dest, 4), ppc_imm(0), ppc_imm((int64_t)ppc_compare_condition(inst)));
}

/* Lowers a sign extension, a zero extension or a truncation. */
static void
ppc_lower_convert(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg dest;
	cg_reg source;
	unsigned dest_size;
	unsigned source_size;

	ppc_check_integer(isel, inst->type);
	ppc_check_integer(isel, inst->from_type);
	dest = ppc_result(isel, inst);
	dest_size = ppc_value_size(inst->type);
	source_size = ppc_value_size(inst->from_type);
	source = ppc_value(isel, &inst->a[0], inst->from_type);

	/* A truncation is a move: the upper bits stay and are never read as the value. */
	if (inst->op == IR_TRUNC) {
		ppc_emit2(isel, PPC_MR, ppc_reg(dest, dest_size), ppc_reg(source, source_size));
		return;
	}

	/* A sign extension is extsb, extsh or extsw. */
	if (inst->op == IR_SEXT) {
		if (inst->from_type == IR_I8)
			ppc_emit2(isel, PPC_EXTSB, ppc_reg(dest, dest_size), ppc_reg(source, source_size));
		else if (inst->from_type == IR_I16)
			ppc_emit2(isel, PPC_EXTSH, ppc_reg(dest, dest_size), ppc_reg(source, source_size));
		else
			ppc_emit2(isel, PPC_EXTSW, ppc_reg(dest, dest_size), ppc_reg(source, source_size));

		return;
	}

	/* A zero extension of a byte or a half is a mask of its low bits, of a word a clear of the upper word. */
	if (inst->from_type == IR_I8)
		ppc_emit_rlwinm(isel, dest, source, 0, 24, 31);
	else if (inst->from_type == IR_I16)
		ppc_emit_rlwinm(isel, dest, source, 0, 16, 31);
	else
		ppc_emit4(isel, PPC_RLDICL, ppc_reg(dest, 8), ppc_reg(source, 4), ppc_imm(0), ppc_imm(32));
}

/*
 * Returns the memory operand of base + offset for an access of size bytes
 * (and, for a block, of extent bytes).
 *
 * The base is a register, a frame slot (an address folded into the access),
 * a constant or a symbol's address.  The displacement of an access is 16
 * signed bits, and for a doubleword load or store (the DS form) a multiple
 * of 4; an offset that is not so is added to the base first.
 */
static struct cg_operand
ppc_memory(
	struct ppc_isel *isel,
	const struct ir_operand *address,
	int64_t offset,
	unsigned size,
	int doubleword_form,
	uint64_t extent)
{
	const struct ir_inst *definition;
	struct cg_operand memory;
	cg_reg base;
	cg_reg adjusted;
	int64_t displacement;
	int32_t slot;
	int fits;

	base = CG_REG_NONE;
	slot = -1;
	displacement = offset;

	/* Takes the base by what the operand is. */
	switch (address->kind) {
	case IR_OPD_VREG:
		/* The address of a slot that was folded names the slot directly; the frame layout resolves its displacement. */
		definition = NULL;
		if (isel->folded_address != NULL)
			definition = isel->folded_address[address->u.vreg];

		if (definition != NULL) {
			if (definition->op != IR_SLOTADDR)
				zc_internal_error(__FILE__, __LINE__, "folded address that is no frame slot");

			slot = isel->slot_map[definition->slot];
		} else {
			base = ppc_vreg(isel, address->u.vreg);
		}
		break;

	case IR_OPD_IMM:
		/* A constant address is put in a register. */
		base = ppc_new_gpr(isel);
		ppc_load_constant(isel, base, ppc_sext(address->u.imm, isel->variant.word * 8), isel->variant.word);
		break;

	case IR_OPD_GLOBAL:
		/* The address of a symbol is made by the CPU's own code. */
		if (isel->symbol_address == NULL)
			zc_internal_error(__FILE__, __LINE__, "symbol operand without a way to make its address");

		base = ppc_new_gpr(isel);
		isel->symbol_address(isel, base, address->u.global.symbol, address->u.global.offset);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no address");
		break;
	}

	/* The displacement reaches every byte of the access when it fits 16 signed bits, and a doubleword access wants a multiple of 4. */
	fits = 1;
	if (displacement < PPC_IMM16_MIN || displacement + (int64_t)extent - 1 > PPC_IMM16_MAX)
		fits = 0;

	if (fits && doubleword_form && ((uint64_t)displacement & 3U) != 0)
		fits = 0;

	/* The offset of a slot is known only after the frame layout, which keeps a slot of 4-byte alignment on a multiple of 4. */
	if (fits && slot >= 0 && doubleword_form && cg_slot_at(isel->out, (uint32_t)slot)->align < 4)
		fits = 0;

	if (fits) {
		if (slot >= 0)
			memory = cg_opd_slot((uint32_t)slot, displacement, size);
		else
			memory = cg_opd_mem(base, CG_REG_NONE, 1, displacement, size);

		/* Succeeded: the memory operand. */
		return memory;
	}

	/* The sum of the base and the displacement is made in a register. */
	adjusted = ppc_new_gpr(isel);
	if (slot >= 0)
		ppc_emit2(isel, PPC_ADDI, ppc_reg(adjusted, isel->variant.word), cg_opd_slot((uint32_t)slot, displacement, isel->variant.word));
	else
		ppc_add_immediate(isel, adjusted, base, displacement, isel->variant.word);

	memory = cg_opd_mem(adjusted, CG_REG_NONE, 1, 0, size);

	/* Succeeded: the memory operand on the sum. */
	return memory;
}

/* Returns a register that holds an address: a register, the address of a folded slot, a constant or a symbol's address. */
static cg_reg
ppc_address_register(
	struct ppc_isel *isel,
	const struct ir_operand *address)
{
	const struct ir_inst *definition;
	cg_reg reg;

	/* A folded slot address is made now. */
	if (address->kind == IR_OPD_VREG) {
		definition = NULL;
		if (isel->folded_address != NULL)
			definition = isel->folded_address[address->u.vreg];

		if (definition != NULL) {
			reg = ppc_new_gpr(isel);
			ppc_emit2(isel, PPC_ADDI, ppc_reg(reg, isel->variant.word), cg_opd_slot((uint32_t)isel->slot_map[definition->slot], 0, isel->variant.word));
			return reg;
		}
	}

	/* Any other operand is a value of the pointer type. */
	if (isel->variant.word == 8)
		reg = ppc_value(isel, address, IR_I64);
	else
		reg = ppc_value(isel, address, IR_I32);

	/* Succeeded: the register. */
	return reg;
}

/* Lowers a load of an integer or of a floating value. */
static void
ppc_lower_load(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	cg_reg dest;
	uint32_t opcode;
	unsigned size;
	unsigned register_size;
	int doubleword_form;

	/* A floating load is lfs or lfd; an integer load is one of the sizes of the memory operand. */
	size = ir_type_size(inst->type);
	doubleword_form = 0;
	if (inst->type == IR_F32 || inst->type == IR_F64) {
		opcode = PPC_LFD;
		if (inst->type == IR_F32)
			opcode = PPC_LFS;

		register_size = size;
	} else {
		ppc_check_integer(isel, inst->type);
		opcode = PPC_LOAD;
		register_size = ppc_value_size(inst->type);
		if (size == 8)
			doubleword_form = 1;
	}

	dest = ppc_result(isel, inst);
	memory = ppc_memory(isel, &inst->a[0], inst->offset, size, doubleword_form, size);

	/* A floating value below the alignment of a word is read in words, which lfs and lfd cannot do there. */
	if (opcode != PPC_LOAD && inst->align != 0 && inst->align < 4) {
		ppc_isel_unaligned_float(isel, dest, memory, size, 1);
		return;
	}

	ppc_emit2(isel, opcode, ppc_reg(dest, register_size), memory);
}

/* Lowers a store of an integer or of a floating value. */
static void
ppc_lower_store(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	cg_reg value;
	uint32_t opcode;
	unsigned size;
	unsigned register_size;
	int doubleword_form;

	/* A floating store is stfs or stfd; an integer store is one of the sizes of the memory operand. */
	size = ir_type_size(inst->type);
	doubleword_form = 0;
	if (inst->type == IR_F32 || inst->type == IR_F64) {
		opcode = PPC_STFD;
		if (inst->type == IR_F32)
			opcode = PPC_STFS;

		register_size = size;
		value = ppc_vreg(isel, inst->a[1].u.vreg);
	} else {
		ppc_check_integer(isel, inst->type);
		opcode = PPC_STORE;
		register_size = ppc_value_size(inst->type);
		value = ppc_value(isel, &inst->a[1], inst->type);
		if (size == 8)
			doubleword_form = 1;
	}

	memory = ppc_memory(isel, &inst->a[0], inst->offset, size, doubleword_form, size);

	/* A floating value below the alignment of a word is written in words, which stfs and stfd cannot do there. */
	if (opcode != PPC_STORE && inst->align != 0 && inst->align < 4) {
		ppc_isel_unaligned_float(isel, value, memory, size, 0);
		return;
	}

	ppc_emit2(isel, opcode, memory, ppc_reg(value, register_size));
}

/*
 * Moves a float or a double between a floating register and memory of an
 * alignment below 4, where lfs, lfd, stfs and stfd raise the alignment
 * interrupt: the words pass through general registers and an aligned slot.
 */
void
ppc_isel_unaligned_float(
	struct ppc_isel *isel,
	cg_reg fpr,
	struct cg_operand memory,
	unsigned size,
	int is_load)
{
	struct cg_operand word;
	cg_reg temporary;
	uint32_t slot;
	unsigned offset;

	slot = cg_slot_new(isel->out, 8, 8);

	/* A store puts the value in the slot first. */
	if (!is_load)
		ppc_emit2(isel, size == 4 ? PPC_STFS : PPC_STFD, cg_opd_slot(slot, 0, size), ppc_reg(fpr, size));

	/* Each word goes between the memory and the slot through a general register. */
	for (offset = 0;
	     offset < size;
	     offset += 4) {
		temporary = ppc_new_gpr(isel);
		word = memory;
		word.u.mem.disp += (int64_t)offset;
		word.size = 4;
		if (is_load) {
			ppc_emit2(isel, PPC_LOAD, ppc_reg(temporary, 4), word);
			ppc_emit2(isel, PPC_STORE, cg_opd_slot(slot, (int64_t)offset, 4), ppc_reg(temporary, 4));
		} else {
			ppc_emit2(isel, PPC_LOAD, ppc_reg(temporary, 4), cg_opd_slot(slot, (int64_t)offset, 4));
			ppc_emit2(isel, PPC_STORE, word, ppc_reg(temporary, 4));
		}
	}

	/* A load reads the value from the slot last. */
	if (is_load)
		ppc_emit2(isel, size == 4 ? PPC_LFS : PPC_LFD, ppc_reg(fpr, size), cg_opd_slot(slot, 0, size));
}

/* Returns the size of the next piece of a block copy or fill: the widest the word, the alignment and the bytes left allow. */
static unsigned
ppc_piece_size(
	const struct ppc_isel *isel,
	uint64_t remaining,
	unsigned align)
{
	unsigned piece;

	/* The widest piece is a word of the CPU, and no wider than the alignment. */
	piece = isel->variant.word;
	while (piece > 1 && piece > align)
		piece = piece / 2;

	/* The last piece is as small as the bytes left. */
	while (piece > 1 && piece > remaining)
		piece = piece / 2;

	/* Succeeded: 1, 2, 4 or 8. */
	return piece;
}

/* Lowers a copy of a block of memory: loads and stores of pieces for a small block, a call of memcpy for a large one. */
static void
ppc_lower_memcpy(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;
	struct cg_operand source;
	struct cg_operand piece_destination;
	struct cg_operand piece_source;
	cg_reg destination_address;
	cg_reg source_address;
	cg_reg temporary;
	uint64_t offset;
	unsigned piece;
	unsigned align;
	int doubleword_form;

	/* A large block is copied by the library. */
	if (inst->size > PPC_INLINE_COPY_LIMIT) {
		destination_address = ppc_address_register(isel, &inst->a[0]);
		source_address = ppc_address_register(isel, &inst->a[1]);
		ppc_runtime_call(isel, "memcpy", destination_address, source_address, inst->size);
		return;
	}

	/* A small block is copied piece by piece; the displacements of the widest pieces are multiples of 4 when the pieces are doublewords. */
	align = inst->align;
	if (align == 0)
		align = 1;

	doubleword_form = 0;
	if (ppc_piece_size(isel, inst->size, align) == 8)
		doubleword_form = 1;

	destination = ppc_memory(isel, &inst->a[0], 0, 1, doubleword_form, inst->size);
	source = ppc_memory(isel, &inst->a[1], 0, 1, doubleword_form, inst->size);

	/* Each piece is loaded into a register of its own and stored. */
	offset = 0;
	while (offset < inst->size) {
		piece = ppc_piece_size(isel, inst->size - offset, align);
		temporary = ppc_new_gpr(isel);
		piece_source = source;
		piece_source.u.mem.disp += (int64_t)offset;
		piece_source.size = piece;
		piece_destination = destination;
		piece_destination.u.mem.disp += (int64_t)offset;
		piece_destination.size = piece;
		ppc_emit2(isel, PPC_LOAD, ppc_reg(temporary, piece == 8 ? 8 : 4), piece_source);
		ppc_emit2(isel, PPC_STORE, piece_destination, ppc_reg(temporary, piece == 8 ? 8 : 4));
		offset += piece;
	}
}

/* Lowers a fill of a block of memory: stores of a repeated byte for a small block, a call of memset for a large one. */
static void
ppc_lower_memset(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;
	struct cg_operand piece_destination;
	cg_reg destination_address;
	cg_reg byte;
	cg_reg pattern;
	uint64_t offset;
	unsigned piece;
	unsigned align;
	int doubleword_form;

	/* A large block is filled by the library, which takes the byte as an int. */
	if (inst->size > PPC_INLINE_COPY_LIMIT) {
		destination_address = ppc_address_register(isel, &inst->a[0]);
		if (inst->a[1].kind == IR_OPD_IMM)
			byte = ppc_isel_constant(isel, inst->a[1].u.imm & 0xffU, 4);
		else
			byte = ppc_vreg(isel, inst->a[1].u.vreg);

		ppc_runtime_call(isel, "memset", destination_address, byte, inst->size);
		return;
	}

	/* A small block is filled piece by piece. */
	align = inst->align;
	if (align == 0)
		align = 1;

	doubleword_form = 0;
	if (ppc_piece_size(isel, inst->size, align) == 8)
		doubleword_form = 1;

	destination = ppc_memory(isel, &inst->a[0], 0, 1, doubleword_form, inst->size);

	/* Each piece is stored from a register that holds the byte repeated to the width of the piece. */
	offset = 0;
	while (offset < inst->size) {
		piece = ppc_piece_size(isel, inst->size - offset, align);
		pattern = ppc_fill_pattern(isel, &inst->a[1], piece);
		piece_destination = destination;
		piece_destination.u.mem.disp += (int64_t)offset;
		piece_destination.size = piece;
		ppc_emit2(isel, PPC_STORE, piece_destination, ppc_reg(pattern, piece == 8 ? 8 : 4));
		offset += piece;
	}
}

/* Returns a register that holds a byte repeated to fill a piece of 1, 2, 4 or 8 bytes. */
static cg_reg
ppc_fill_pattern(
	struct ppc_isel *isel,
	const struct ir_operand *byte,
	unsigned piece)
{
	cg_reg pattern;
	cg_reg low;
	cg_reg repeat;
	uint64_t value;
	uint64_t ones;
	unsigned number;
	unsigned size;

	/* The multiplier that repeats a byte over the piece: 1, 0x0101, 0x01010101 or 0x0101010101010101. */
	ones = 0;
	for (number = 0;
	     number < piece;
	     number++)
		ones = (ones << 8) | 1U;

	size = 4;
	if (piece == 8)
		size = 8;

	/* A constant byte repeats at compile time. */
	if (byte->kind == IR_OPD_IMM) {
		value = (byte->u.imm & 0xffU) * ones;
		pattern = ppc_isel_constant(isel, value, size);
		return pattern;
	}

	/* A byte of one piece is used as it is: the store takes the low byte. */
	low = ppc_vreg(isel, byte->u.vreg);
	if (piece == 1)
		return low;

	/* A wider piece is the low byte times the repeating multiplier. */
	pattern = ppc_new_gpr(isel);
	ppc_emit_rlwinm(isel, pattern, low, 0, 24, 31);
	repeat = ppc_isel_constant(isel, ones, size);
	ppc_emit_rrr(isel, PPC_MULL, pattern, pattern, repeat, size);

	/* Succeeded: the register that holds the repeated byte. */
	return pattern;
}

/* Calls memcpy or memset: r3 and r4 get the first two registers and r5 the size; the 64-bit CPU follows the call with the word the linker may rewrite. */
static void
ppc_runtime_call(
	struct ppc_isel *isel,
	const char *name,
	cg_reg first,
	cg_reg second,
	uint64_t size)
{
	struct cg_inst *call;
	uint32_t symbol;
	unsigned word;

	word = isel->variant.word;

	/* The arguments are copied into the argument registers. */
	ppc_emit_rr(isel, PPC_MR, PPC_R3, first, word);
	ppc_emit_rr(isel, PPC_MR, PPC_R4, second, word);
	ppc_load_constant(isel, PPC_R5, (int64_t)size, word);

	/* The call reads the three registers named in its packed operand. */
	symbol = ir_module_runtime_symbol(isel->module, name);
	call = ppc_append(isel, PPC_BL, 2);
	call->op[0] = cg_opd_sym(symbol + 1, 0, CG_REF_CALL);
	call->op[1] = ppc_imm(3);
	isel->out->has_calls = 1;

	/* The 64-bit CPU needs a parameter save area for a call with arguments, and a word after the call. */
	if (word == 8) {
		if (isel->max_call_stack < PPC_CALL_AREA_BYTES)
			isel->max_call_stack = PPC_CALL_AREA_BYTES;

		ppc_append(isel, PPC_NOP_AFTER_CALL, 0);
	}
}

/*
 * Lowers a return: the value goes to r3 (r3 and r4 for a 64-bit pair, f1 for
 * a floating value), extended as the function's result type is, and the
 * return reads the registers its mask names.
 */
static void
ppc_lower_return(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_pair pair;
	cg_reg value;
	enum ir_type type;
	unsigned mask;
	unsigned size;
	unsigned bits;

	type = isel->func->ret_type;
	mask = 0;

	/* A return of no value reads no register. */
	if (type == IR_VOID || inst->a[0].kind == IR_OPD_NONE) {
		ppc_emit1(isel, PPC_BLR, ppc_imm(0));
		return;
	}

	if (type == IR_BLK)
		zc_internal_error(__FILE__, __LINE__, "return of an aggregate in the shared core");

	/* A floating value is moved to f1. */
	if (type == IR_F32 || type == IR_F64) {
		value = ppc_vreg(isel, inst->a[0].u.vreg);
		ppc_emit2(isel, PPC_FMR, ppc_reg(PPC_F1, ir_type_size(type)), ppc_reg(value, ir_type_size(type)));
		ppc_emit1(isel, PPC_BLR, ppc_imm(4));
		return;
	}

	/* A 64-bit pair on the 32-bit CPU: the high word in r3, the low word in r4 (big endian). */
	if (type == IR_I64 && isel->variant.word == 4) {
		pair = cg_pair_of(&isel->pairs, inst->a[0].u.vreg);
		ppc_emit_rr(isel, PPC_MR, PPC_R3, pair.high, 4);
		ppc_emit_rr(isel, PPC_MR, PPC_R4, pair.low, 4);
		ppc_emit1(isel, PPC_BLR, ppc_imm(3));
		return;
	}

	/* A word of at most the word size is extended as the result type says (a byte or half to a word, a word to a doubleword on the 64-bit CPU). */
	ppc_check_integer(isel, type);
	size = ppc_value_size(type);
	bits = ppc_type_bits(type);
	value = ppc_value(isel, &inst->a[0], type);
	if (bits < isel->variant.word * 8 && isel->func->ret_ext == IR_EXT_ZERO) {
		if (bits < 32)
			ppc_emit_rlwinm(isel, PPC_R3, value, 0, 32 - bits, 31);
		else
			ppc_emit4(isel, PPC_RLDICL, ppc_reg(PPC_R3, 8), ppc_reg(value, 4), ppc_imm(0), ppc_imm(32));
	} else if (bits < isel->variant.word * 8) {
		if (bits == 8)
			ppc_emit_rr(isel, PPC_EXTSB, PPC_R3, value, 4);
		else if (bits == 16)
			ppc_emit_rr(isel, PPC_EXTSH, PPC_R3, value, 4);
		else
			ppc_emit2(isel, PPC_EXTSW, ppc_reg(PPC_R3, 8), ppc_reg(value, 4));
	} else {
		ppc_emit_rr(isel, PPC_MR, PPC_R3, value, size);
	}

	mask = 1;
	ppc_emit1(isel, PPC_BLR, ppc_imm((int64_t)mask));
}

/* Lowers a conditional branch: on the CR field a fused comparison wrote, else on the value compared with zero. */
static void
ppc_lower_conditional_branch(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_inst *fused;
	cg_reg condition;
	uint32_t target;
	uint32_t true_block;
	uint32_t false_block;
	uint64_t bits;

	true_block = ppc_ir_block(isel, inst->a[1].u.block);
	false_block = ppc_ir_block(isel, inst->a[2].u.block);

	/* A branch on a constant goes one way. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		bits = inst->a[0].u.imm & 0xffffffffU;
		target = false_block;
		if (bits != 0)
			target = true_block;

		isel->fused_compare = NULL;
		ppc_emit1(isel, PPC_B, cg_opd_block(target));
		return;
	}

	/* A branch on the comparison just made reads the field the comparison wrote. */
	fused = isel->fused_compare;
	isel->fused_compare = NULL;
	if (fused != NULL && inst->a[0].kind == IR_OPD_VREG && inst->a[0].u.vreg == fused->result) {
		if (fused->op == IR_FCMP) {
			/* A floating comparison wrote cr1. */
			ppc_emit3(isel, PPC_BC, ppc_imm(1), ppc_imm((int64_t)ppc_float_condition(fused)), cg_opd_block(true_block));
			ppc_emit1(isel, PPC_B, cg_opd_block(false_block));
			return;
		}

		if (fused->op != IR_ICMP)
			zc_internal_error(__FILE__, __LINE__, "branch on a comparison that is neither an integer nor a floating one");

		ppc_emit3(isel, PPC_BC, ppc_imm(0), ppc_imm((int64_t)ppc_compare_condition(fused)), cg_opd_block(true_block));
		ppc_emit1(isel, PPC_B, cg_opd_block(false_block));
		return;
	}

	/* Any other value is true when it is not zero. */
	condition = ppc_value(isel, &inst->a[0], IR_I32);
	ppc_emit2(isel, PPC_CMPI, ppc_reg(condition, 4), ppc_imm(0));
	ppc_emit3(isel, PPC_BC, ppc_imm(0), ppc_imm(PPC_CC_NE), cg_opd_block(true_block));
	ppc_emit1(isel, PPC_B, cg_opd_block(false_block));
}

/*
 * Lowers a switch as a jump table: the index is the value less the first
 * case, extended to the word; a range check sends an index above the last
 * case to the default; the table is in a block of its own.
 */
static void
ppc_lower_switch_table(
	struct ppc_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	cg_reg index;
	cg_reg extended;
	uint32_t table_block;
	uint32_t target;
	uint64_t first;
	uint64_t span;
	uint64_t wanted;
	uint64_t entry;
	unsigned bits;
	unsigned add_size;
	unsigned table_number;
	unsigned case_number;

	table = inst->switch_table;
	bits = ppc_type_bits(inst->type);
	first = table->cases[0].value;
	span = table->cases[table->case_count - 1].value - first;

	/* The first case becomes index 0; a 64-bit value is subtracted whole, any other as a word. */
	add_size = 4;
	if (bits == 64)
		add_size = 8;

	index = value;
	if (first != 0) {
		index = ppc_new_gpr(isel);
		ppc_add_immediate(isel, index, value, (int64_t)((uint64_t)0 - first), add_size);
	}

	/* A word on the 64-bit CPU has undefined upper bits, which are cleared so that the index compares and addresses as a doubleword. */
	if (isel->variant.word == 8 && bits == 32) {
		extended = ppc_new_gpr(isel);
		ppc_emit4(isel, PPC_RLDICL, ppc_reg(extended, 8), ppc_reg(index, 8), ppc_imm(0), ppc_imm(32));
		index = extended;
	}

	/* An index above the last case goes to the default. */
	table_block = cg_block_new(isel->out)->index;
	ppc_emit2(isel, PPC_CMPLI, ppc_reg(index, isel->variant.word), ppc_imm((int64_t)span));
	ppc_emit3(isel, PPC_BC, ppc_imm(0), ppc_imm(PPC_CC_GT), cg_opd_block(ppc_ir_block(isel, table->default_block)));
	ppc_emit1(isel, PPC_B, cg_opd_block(table_block));

	/* The table block jumps through the table, which has one entry for each value from the first case to the last. */
	isel->current = table_block;
	table_number = isel->jump_table_count;
	isel->jump_table_count++;
	ppc_emit2(isel, PPC_JMP_TABLE, ppc_reg(index, isel->variant.word), ppc_imm((int64_t)table_number));

	case_number = 0;
	for (entry = 0;
	     entry <= span;
	     entry++) {
		wanted = first + entry;
		target = table->default_block;
		if (table->cases[case_number].value == wanted) {
			target = table->cases[case_number].block;
			if (case_number + 1 < table->case_count)
				case_number++;
		}

		ppc_emit1(isel, PPC_JT_TARGET, cg_opd_block(ppc_ir_block(isel, target)));
	}
}

/* Lowers a switch as a chain of compares, each in a block of its own, ending in a jump to the default. */
static void
ppc_lower_switch_chain(
	struct ppc_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	uint32_t next_block;
	unsigned number;

	table = inst->switch_table;

	/* Compares the value with each case value in turn. */
	for (number = 0;
	     number < table->case_count;
	     number++) {
		ppc_compare_constant(isel, value, table->cases[number].value, inst->type);
		ppc_emit3(isel, PPC_BC, ppc_imm(0), ppc_imm(PPC_CC_EQ), cg_opd_block(ppc_ir_block(isel, table->cases[number].block)));

		/* A mismatch goes on to the next compare, which sits in a new block. */
		if (number + 1 < table->case_count) {
			next_block = cg_block_new(isel->out)->index;
			ppc_emit1(isel, PPC_B, cg_opd_block(next_block));
			isel->current = next_block;
		}
	}

	/* No case matched. */
	ppc_emit1(isel, PPC_B, cg_opd_block(ppc_ir_block(isel, table->default_block)));
}

/* Appends a barrier instruction, which has no operand. */
static void
ppc_emit_barrier(
	struct ppc_isel *isel,
	uint32_t opcode)
{
	/* The barrier names no register. */
	ppc_append(isel, opcode, 0);
}

/*
 * Appends the barrier that must come before an access of the given memory order.
 *
 * A release access, and an acquire-release one, is preceded by lwsync on the 64-bit CPU; a sequentially consistent
 * one by sync.  The 32-bit CPU uses sync for each of them.  A relaxed, a consume and an acquire access need nothing
 * before.
 */
static void
ppc_barrier_before(
	struct ppc_isel *isel,
	enum ir_memory_order order)
{
	/* No barrier before a relaxed, a consume or an acquire access. */
	if (order == IR_ORDER_RELAXED || order == IR_ORDER_CONSUME || order == IR_ORDER_ACQUIRE)
		return;

	/* A sequentially consistent access is fenced by sync on both CPUs, and so is every release on the 32-bit CPU. */
	if (order == IR_ORDER_SEQ_CST || isel->variant.word == 4) {
		ppc_emit_barrier(isel, PPC_SYNC);
		return;
	}

	/* A release or an acquire-release access on the 64-bit CPU. */
	ppc_emit_barrier(isel, PPC_LWSYNC);
}

/*
 * Appends the barrier that must come after a load-and-reserve loop of the given memory order.
 *
 * An acquire, an acquire-release and a sequentially consistent read-modify-write is followed by isync, which keeps
 * the later accesses from starting before the store-conditional has succeeded.
 */
static void
ppc_barrier_after(
	struct ppc_isel *isel,
	enum ir_memory_order order)
{
	/* A relaxed or a release operation orders nothing after it. */
	if (order == IR_ORDER_RELAXED || order == IR_ORDER_RELEASE)
		return;

	/* Every other order keeps the later accesses behind the loop. */
	ppc_emit_barrier(isel, PPC_ISYNC);
}

/* Returns the access size of an atomic instruction in bytes, after refusing a size the reservation loops do not cover (a byte, a halfword, a word or a doubleword are covered). */
static unsigned
ppc_atomic_size(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	unsigned size;

	/* An integer of this CPU's registers, and a size of a word or a doubleword. */
	ppc_check_integer(isel, inst->type);
	size = ir_type_size(inst->type);
	if (size != 1 && size != 2 && size != 4 && size != 8)
		zc_error(isel->diag, &inst->loc, "%s: the PowerPC lowering has no atomic update of %u bytes", isel->out->name, size);

	/* Succeeded: 1, 2, 4 or 8. */
	return size;
}

/*
 * Lowers an atomic load.
 *
 * A relaxed load is the plain load.  An acquire or a consume load is followed by a barrier (lwsync, sync on the
 * 32-bit CPU); a sequentially consistent load is also preceded by sync, which orders it after an earlier
 * sequentially consistent store.  An order that a load cannot have (release, acquire-release) is taken as sequentially
 * consistent.
 */
static void
ppc_lower_atomic_load(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	cg_reg dest;
	unsigned size;
	int doubleword_form;

	ppc_check_integer(isel, inst->type);
	size = ir_type_size(inst->type);
	doubleword_form = 0;
	if (size == 8)
		doubleword_form = 1;

	/* A sequentially consistent load starts after a sync. */
	if (inst->order != IR_ORDER_RELAXED && inst->order != IR_ORDER_CONSUME && inst->order != IR_ORDER_ACQUIRE)
		ppc_emit_barrier(isel, PPC_SYNC);

	/* The load itself. */
	dest = ppc_result(isel, inst);
	memory = ppc_memory(isel, &inst->a[0], 0, size, doubleword_form, size);
	ppc_emit2(isel, PPC_LOAD, ppc_reg(dest, ppc_value_size(inst->type)), memory);

	/* Every order but relaxed ends with the barrier that keeps later accesses behind the load. */
	if (inst->order == IR_ORDER_RELAXED)
		return;

	if (isel->variant.word == 4)
		ppc_emit_barrier(isel, PPC_SYNC);
	else
		ppc_emit_barrier(isel, PPC_LWSYNC);
}

/*
 * Lowers an atomic store.
 *
 * A relaxed store is the plain store.  A release store is preceded by a barrier (lwsync, sync on the 32-bit CPU); a
 * sequentially consistent store is preceded by sync.  An order that a store cannot have (acquire, consume,
 * acquire-release) is taken as sequentially consistent.
 */
static void
ppc_lower_atomic_store(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	cg_reg value;
	unsigned size;
	int doubleword_form;

	ppc_check_integer(isel, inst->type);
	size = ir_type_size(inst->type);
	doubleword_form = 0;
	if (size == 8)
		doubleword_form = 1;

	/* The value is made before the barrier, so that the barrier is the last thing before the store. */
	value = ppc_value(isel, &inst->a[1], inst->type);
	memory = ppc_memory(isel, &inst->a[0], 0, size, doubleword_form, size);

	/* A release store waits for the earlier accesses; the others that are not relaxed wait for all of them. */
	if (inst->order == IR_ORDER_RELEASE)
		ppc_barrier_before(isel, IR_ORDER_RELEASE);
	else if (inst->order != IR_ORDER_RELAXED)
		ppc_barrier_before(isel, IR_ORDER_SEQ_CST);

	/* The store itself. */
	ppc_emit2(isel, PPC_STORE, memory, ppc_reg(value, ppc_value_size(inst->type)));
}

/*
 * Lowers an atomic read-modify-write.
 *
 * The address goes to r3 and the operand to r4, the loop leaves the old value in r5, and the old value is the result.
 * The loop is the same for every order; the barriers are around it.
 */
static void
ppc_lower_atomic_rmw(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_inst *loop;
	cg_reg address;
	cg_reg value;
	cg_reg result;
	unsigned size;
	unsigned value_size;

	size = ppc_atomic_size(isel, inst);
	value_size = ppc_value_size(inst->type);
	address = ppc_address_register(isel, &inst->a[0]);
	value = ppc_value(isel, &inst->a[1], inst->type);

	/* The address and the operand go to the registers the loop uses. */
	ppc_emit2(isel, PPC_MR, ppc_reg(PPC_R3, isel->variant.word), ppc_reg(address, isel->variant.word));
	ppc_emit2(isel, PPC_MR, ppc_reg(PPC_R4, value_size), ppc_reg(value, value_size));

	/* The loop carries the operation and the width of the access in its one operand. */
	ppc_barrier_before(isel, inst->order);
	loop = ppc_append(isel, PPC_ATOMIC_RMW_LOOP, 1);
	loop->op[0] = ppc_imm((int64_t)inst->rmw_op | ((int64_t)size << 8));
	ppc_barrier_after(isel, inst->order);

	/* The old value is the result. */
	if (inst->result != 0) {
		result = ppc_result(isel, inst);
		ppc_emit2(isel, PPC_MR, ppc_reg(result, value_size), ppc_reg(PPC_R5, value_size));
	}
}

/*
 * Lowers a compare-and-exchange.
 *
 * The expected value is read from its place before the loop, which leaves the value it found in r6.  The result is
 * whether that is the expected value, and a failed exchange writes it where the expected value was.  The barriers
 * of the memory order of a successful exchange are around the loop and hold on the failing path too, which is
 * stronger than the order on failure asks for.
 */
static void
ppc_lower_cmpxchg(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_inst *loop;
	struct cg_operand expected_place;
	cg_reg object;
	cg_reg expected;
	cg_reg desired;
	cg_reg result;
	cg_reg found;
	uint32_t store_block;
	uint32_t done_block;
	unsigned size;
	unsigned value_size;

	size = ppc_atomic_size(isel, inst);
	value_size = ppc_value_size(inst->type);
	object = ppc_address_register(isel, &inst->a[0]);
	expected = ppc_address_register(isel, &inst->a[1]);
	desired = ppc_value(isel, &inst->a[2], inst->type);
	expected_place = cg_opd_mem(expected, CG_REG_NONE, 1, 0, size);

	/* The object's address, the expected value and the new value go to the registers the loop uses. */
	ppc_emit2(isel, PPC_MR, ppc_reg(PPC_R3, isel->variant.word), ppc_reg(object, isel->variant.word));
	ppc_emit2(isel, PPC_LOAD, ppc_reg(PPC_R4, value_size), expected_place);
	ppc_emit2(isel, PPC_MR, ppc_reg(PPC_R5, value_size), ppc_reg(desired, value_size));

	/* The loop carries the width of the access in its one operand. */
	ppc_barrier_before(isel, inst->order);
	loop = ppc_append(isel, PPC_CMPXCHG_LOOP, 1);
	loop->op[0] = ppc_imm((int64_t)size);
	ppc_barrier_after(isel, inst->order);

	/* The result is whether the value found was the expected one. */
	ppc_emit2(isel, PPC_CMP, ppc_reg(PPC_R6, value_size), ppc_reg(PPC_R4, value_size));
	if (inst->result != 0) {
		result = ppc_result(isel, inst);
		ppc_emit3(isel, PPC_SETCC, ppc_reg(result, 4), ppc_imm(0), ppc_imm(PPC_CC_EQ));
	}

	found = ppc_new_gpr(isel);
	ppc_emit2(isel, PPC_MR, ppc_reg(found, value_size), ppc_reg(PPC_R6, value_size));

	/* A failed exchange writes the value found where the expected one was. */
	store_block = cg_block_new(isel->out)->index;
	done_block = cg_block_new(isel->out)->index;
	ppc_emit3(isel, PPC_BC, ppc_imm(0), ppc_imm(PPC_CC_EQ), cg_opd_block(done_block));
	ppc_emit1(isel, PPC_B, cg_opd_block(store_block));

	isel->current = store_block;
	ppc_emit2(isel, PPC_STORE, expected_place, ppc_reg(found, value_size));
	ppc_emit1(isel, PPC_B, cg_opd_block(done_block));

	/* The rest of the function goes on in the block both paths join. */
	isel->current = done_block;
}

/*
 * Lowers a fence.
 *
 * A sequentially consistent fence is sync; an acquire, a release, an acquire-release and a consume fence is lwsync on
 * the 64-bit CPU and sync on the 32-bit CPU.  A relaxed fence and a signal fence order nothing between processors and
 * write nothing.
 */
static void
ppc_lower_fence(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	/* A signal fence and a relaxed fence only constrain the compiler. */
	if ((inst->flags & IR_FLAG_SIGNAL_FENCE) != 0)
		return;

	if (inst->order == IR_ORDER_RELAXED)
		return;

	/* The full barrier for sequential consistency, and for every order on the 32-bit CPU. */
	if (inst->order == IR_ORDER_SEQ_CST || isel->variant.word == 4) {
		ppc_emit_barrier(isel, PPC_SYNC);
		return;
	}

	/* The lighter barrier of the 64-bit CPU. */
	ppc_emit_barrier(isel, PPC_LWSYNC);
}
