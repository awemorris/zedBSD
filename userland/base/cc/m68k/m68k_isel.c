/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for m68k: IR into MIR over virtual registers.
 *
 * Integer values live in the data registers; a value used as the base of a
 * memory access is moved to an address register first.  A 64-bit integer and
 * a software-floating double live in two virtual registers (the low half and
 * the high half, which the big-endian memory image holds the other way
 * round); a hardware-floating value lives in a frame slot of its own, since
 * fp0 and fp1 are only the temporaries of one instruction sequence.
 *
 * The register classes are the data registers d0 to d5 and the address
 * registers a0 to a3.  d6 and d7 are the spill scratch registers of the data
 * class, a4 and a5 those of the address class; a6 is the frame pointer and a7
 * the stack pointer, so neither is allocated.  A scratch register survives a
 * call, so a function that spills saves it.
 *
 * Operands are written source first and destination last, as in the text.
 * The size of a register operand is the width of the access (4 unless a byte
 * or a half is named); the size of a memory operand is the width of the
 * access.  Narrow integers keep undefined upper bits: an operation that cares
 * (a right shift, a division, a switch) extends first, a comparison uses the
 * width of its operands, and the arithmetic that does not care works on the
 * whole register.
 *
 * What the instructions of the MIR mean:
 *   MOVE src, dst          a copy of 1, 2 or 4 bytes between a register, an immediate,
 *                          a symbol's address (a CG_OPD_SYM source) and memory; memory to
 *                          memory is one instruction; an address register as the source
 *                          is copied to a data register (it is never the destination:
 *                          MOVEA is)
 *   MOVEQ imm, dst         a small constant (-128 to 127) in a data register
 *   MOVEA src, dst         a long copy into an address register
 *   LEA mem, an            the address of a memory operand; with an immediate source
 *                          the address of jump table n
 *   ADD SUB AND OR EOR src, dst   the destination is read and written; ADD and SUB with
 *                          an address register as the destination do not touch the flags
 *   ADDX SUBX src, dst     two data registers; the carry or borrow is the X flag
 *   NOT NEG NEGX EXT EXTB dst     in place; EXT is word to long, EXTB byte to long
 *   MULS DIVS DIVU src, dst       32 bit by 32 bit to 32 bit
 *   DIVSL DIVUL src, d1, q        the quotient replaces q and the remainder goes to d1
 *   LSL LSR ASR count, dst        the count is an immediate of 1 to 8 or a data register
 *   CMP src, dst           flags of dst - src at the width of the operands
 *   TST src                flags of src
 *   SCC cond, dst          the low byte of dst is 0xff or 0
 *   BCC cond, block        BRA block
 *   JMP_TABLE mem, n       jumps to table base plus the entry, then JT_TARGET entries follow
 *   JSR target, stack, flags   a call (target: a symbol, or memory whose base is an address register);
 *                          stack is the size of the argument area and flags bit 0 says a0 holds
 *                          a hidden result pointer
 *   RTS mask               bit 0 reads d0 and bit 1 reads d1
 *   ALLOCA_ADDR dst        the lowest address of the block the last allocation made
 *   FMOVE src, dst         between a frame slot (or memory) and fp0 or fp1; the size of the memory
 *                          operand (4 or 8) is single or double precision
 *   CAS dc, du, mem        compares dc with the memory at the width of the operands: when they are equal
 *                          du is stored and Z is set, else the memory is read into dc and Z is clear
 * A flag changing instruction (CMP, TST, the carry chains) is followed by the
 * instruction that reads the flags with nothing between but instructions that
 * do not change what that instruction reads.
 *
 * A function's own frame is addressed through a6, the outgoing arguments through a7.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/* A copy or fill of at most this many bytes is written out inline; a larger one calls memcpy or memset. */
#define M68K_INLINE_BLOCK_LIMIT		32U

/* The most values a jump table may have, and the largest span of case values it may cover. */
#define M68K_JUMP_TABLE_LIMIT		65536U

/* The offset of the first argument from a6: the saved a6 and the return address come first. */
#define M68K_ARGUMENT_OFFSET		8

/* The size of the frame slot of one hardware-floating value: a double. */
#define M68K_FP_SLOT_SIZE		8U

/* The size of a data register and so of a word of memory. */
#define M68K_WORD			4U

/* The alignment the frame keeps for its slots: a6 is a multiple of 2, a slot offset from it a multiple of 4. */
#define M68K_SLOT_ALIGN			4U

/* The largest alignment of a stack allocation that is rounded up in the block. */
#define M68K_ALLOCA_ALIGN_LIMIT		16U

/* The largest displacement of a memory operand with a base register. */
#define M68K_DISPLACEMENT_LIMIT		32767

/* The largest count a shift instruction takes as an immediate. */
#define M68K_SHIFT_IMMEDIATE_LIMIT	8U

/*
 * The data registers allocation may use, in preference order: the caller-saved
 * d0 and d1 first so that a leaf function saves nothing.
 */
static const cg_reg m68k_data_allocatable[] = {
	M68K_D0, M68K_D1, M68K_D2, M68K_D3, M68K_D4, M68K_D5,
	CG_REG_NONE
};

/*
 * The two data registers reserved for spill reloads.
 */
static const cg_reg m68k_data_scratch[] = {
	M68K_D6, M68K_D7, CG_REG_NONE
};

/*
 * The address registers allocation may use, in preference order.
 */
static const cg_reg m68k_addr_allocatable[] = {
	M68K_A0, M68K_A1, M68K_A2, M68K_A3,
	CG_REG_NONE
};

/*
 * The two address registers reserved for spill reloads.
 */
static const cg_reg m68k_addr_scratch[] = {
	M68K_A4, M68K_A5, CG_REG_NONE
};

/*
 * The callee-saved data registers d2 to d7 and address registers a2 to a5.
 */
#define M68K_DATA_CALLEE_SAVED	((uint64_t)0x3FU << M68K_D2)
#define M68K_ADDR_CALLEE_SAVED	((uint64_t)0x0FU << M68K_A2)

/*
 * The register classes of m68k: the data registers and the address registers (a spilled value is one word in both).
 *
 * Values referenced: the GNU m68k ABI as observed in objects compiled by GCC 14.4.0 for m68k-elf (d2 to d7 and
 * a2 to a6 belong to the caller: the prologue saves them with the movem.l mask 0x3f3e; d0, d1, a0 and a1 are
 * volatile).
 */
static const struct cg_reg_class m68k_classes[2] = {
	{ "data", 4, m68k_data_allocatable, m68k_data_scratch, M68K_DATA_CALLEE_SAVED },
	{ "addr", 4, m68k_addr_allocatable, m68k_addr_scratch, M68K_ADDR_CALLEE_SAVED }
};

/*
 * The registers every call destroys (caller-saved), CG_REG_NONE-terminated: d0, d1, a0, a1 and the two floating
 * point temporaries.
 *
 * Values referenced: the GNU m68k ABI as observed in objects compiled by GCC 14.4.0 for m68k-elf (d0, d1, a0, a1, fp0
 * and fp1 belong to the callee).
 */
static const cg_reg m68k_call_clobbers[] = {
	M68K_D0, M68K_D1, M68K_A0, M68K_A1, M68K_FP0, M68K_FP1, CG_REG_NONE
};

/*
 * The registers a call may write as results: d0 and d1.
 */
static const cg_reg m68k_call_results[] = {
	M68K_D0, M68K_D1, CG_REG_NONE
};

/*
 * The registers the call that reads the thread pointer writes as its result: a0, which the thread-local access sequence
 * reads (the function also leaves the same value in d0, which no sequence uses).
 */
static const cg_reg m68k_tls_call_results[] = {
	M68K_A0, CG_REG_NONE
};

/*
 * The registers a call that is passed a hidden result pointer reads: a0.
 */
static const cg_reg m68k_hidden_pointer_use[] = {
	M68K_A0, CG_REG_NONE
};

/*
 * The implicit uses of a return, by the mask of d0 (1) and d1 (2), each terminated.
 */
static const cg_reg m68k_return_uses[4][3] = {
	{ CG_REG_NONE, CG_REG_NONE, CG_REG_NONE },
	{ M68K_D0, CG_REG_NONE, CG_REG_NONE },
	{ M68K_D1, CG_REG_NONE, CG_REG_NONE },
	{ M68K_D0, M68K_D1, CG_REG_NONE }
};

/*
 * IR integer comparison condition (enum ir_cond from IR_EQ) -> the condition field of Bcc and Scc.
 *
 * Values referenced: [M68KPRM] 3.6 Table 3-19 (EQ, NE, LT, LE, GT, GE, CS (lower), LS, HI, CC (higher or same)).
 */
static const unsigned char m68k_icmp_condition[10] = {
	M68K_CC_EQ, M68K_CC_NE, M68K_CC_LT, M68K_CC_LE, M68K_CC_GT, M68K_CC_GE,
	M68K_CC_CS, M68K_CC_LS, M68K_CC_HI, M68K_CC_CC
};

/*
 * The code generator of m68k.
 */
const struct cg_target_ops m68k_cg_target_ops = {
	&zc_target_m68k,
	2,
	m68k_classes,
	m68k_lower_function,
	m68k_operand_info,
	m68k_successors,
	m68k_spill_code,
	m68k_finish_frame,
	m68k_emit_body,
	m68k_register_name,
	NULL,
	NULL
};

static int m68k_is_pair_hard(enum ir_type type);
static int m68k_is_pair_soft(enum ir_type type);
static unsigned m68k_word_count(enum ir_type type);
static int64_t m68k_word_offset(enum ir_type type, unsigned word);
static int m68k_in_fp_slot(const struct m68k_isel *isel, enum ir_type type);
static void m68k_count_uses(struct m68k_isel *isel);
static void m68k_note_use(unsigned *use_count, const struct ir_operand *operand);
static int m68k_slot_overaligned(const struct m68k_isel *isel, uint32_t ir_slot);
static void m68k_round_slot_address(struct m68k_isel *isel, uint32_t ir_slot, cg_reg result);
static int m68k_foldable_address(const struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_map_registers(struct m68k_isel *isel);
static void m68k_lower_entry(struct m68k_isel *isel);
static void m68k_lower_block(struct m68k_isel *isel, const struct ir_block *block);
static void m68k_lower_inst(struct m68k_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static int m68k_branch_fused(const struct m68k_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static cg_reg m68k_new_data(struct m68k_isel *isel);
static cg_reg m68k_new_address(struct m68k_isel *isel);
static struct cg_inst *m68k_append(struct m68k_isel *isel, uint32_t opcode, unsigned operand_count);
static void m68k_emit1(struct m68k_isel *isel, uint32_t opcode, struct cg_operand first);
static void m68k_emit2(struct m68k_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static void m68k_emit3(struct m68k_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static uint32_t m68k_new_block(struct m68k_isel *isel);
static uint32_t m68k_ir_block(const struct m68k_isel *isel, uint32_t block);
static int64_t m68k_sign_extend(uint64_t value, unsigned size);
static int64_t m68k_constant_word(uint64_t bits, enum ir_type type, unsigned word);
static void m68k_move_constant(struct m68k_isel *isel, cg_reg dst, int64_t value);
static struct cg_operand m68k_value(struct m68k_isel *isel, const struct ir_operand *operand, enum ir_type type);
static struct cg_operand m68k_register_value(struct m68k_isel *isel, const struct ir_operand *operand, enum ir_type type);
static struct cg_operand m68k_result_word(const struct m68k_isel *isel, ir_vreg vreg, unsigned word);
static struct cg_operand m68k_source_word(struct m68k_isel *isel, const struct ir_operand *operand, enum ir_type type, unsigned word);
static void m68k_move_word(struct m68k_isel *isel, struct cg_operand dst, struct cg_operand src);
static cg_reg m68k_widen(struct m68k_isel *isel, const struct ir_operand *operand, enum ir_type type, int is_signed);
static struct cg_operand m68k_memory_at(const struct cg_operand *memory, int64_t extra, unsigned size);
static cg_reg m68k_memory_address(struct m68k_isel *isel, const struct cg_operand *memory);
static struct cg_operand m68k_address(struct m68k_isel *isel, const struct ir_operand *base, int64_t offset, unsigned size);
static void m68k_lower_global_address(struct m68k_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
static cg_reg m68k_lower_tls_address(struct m68k_isel *isel, uint32_t symbol, int64_t offset);
static int m68k_is_tls_call_target(const struct cg_operand *operand);
static struct cg_operand m68k_call_target(uint32_t symbol);
static void m68k_copy_inline(struct m68k_isel *isel, const struct cg_operand *dst, const struct cg_operand *src, uint64_t size, unsigned align);
static void m68k_copy_memory(struct m68k_isel *isel, const struct cg_operand *dst, const struct cg_operand *src, uint64_t size, unsigned align);
static void m68k_load_value(struct m68k_isel *isel, enum ir_type type, ir_vreg result, const struct cg_operand *memory);
static void m68k_store_value(struct m68k_isel *isel, enum ir_type type, const struct cg_operand *memory, const struct ir_operand *value);
static void m68k_put_operand(struct m68k_isel *isel, cg_reg dst, struct cg_operand source);
static void m68k_lower_copy(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_constant(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_two_address(struct m68k_isel *isel, uint32_t opcode, cg_reg result, struct cg_operand first, struct cg_operand second);
static void m68k_lower_binary(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_pair_logic(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_unary(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_multiply(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_division(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_shift_by(struct m68k_isel *isel, uint32_t opcode, cg_reg target, unsigned count);
static void m68k_lower_shift(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_icmp(struct m68k_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static void m68k_lower_int_conversion(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_float(struct m68k_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void m68k_lower_load(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_store(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_memcpy(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_memset(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_alloca(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_runtime_call(struct m68k_isel *isel, const char *name, const struct cg_operand *first, const struct cg_operand *second, const struct cg_operand *third);
static void m68k_lower_call(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_store_argument(struct m68k_isel *isel, const struct ir_call_arg *arg, const struct m68k_arg_loc *loc);
static void m68k_take_call_result(struct m68k_isel *isel, const struct ir_inst *inst, const struct m68k_call_layout *layout);
static void m68k_store_result_registers(struct m68k_isel *isel, const struct cg_operand *memory, const struct ir_agg *agg);
static void m68k_load_result_registers(struct m68k_isel *isel, const struct cg_operand *memory, const struct ir_agg *agg);
static void m68k_lower_return(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_branch(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_switch(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_switch_table(struct m68k_isel *isel, const struct ir_inst *inst, cg_reg value);
static void m68k_lower_switch_chain(struct m68k_isel *isel, const struct ir_inst *inst, cg_reg value);
static void m68k_lower_switch_pair(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_vastart(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_vaarg(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_unsupported(struct m68k_isel *isel, const struct ir_inst *inst);
static unsigned m68k_atomic_size(const struct ir_inst *inst);
static struct cg_operand m68k_atomic_object(struct m68k_isel *isel, const struct ir_operand *address, unsigned size);
static void m68k_lower_atomic_load(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_atomic_store(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_atomic_rmw(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_lower_cmpxchg(struct m68k_isel *isel, const struct ir_inst *inst);
static cg_reg m68k_pair_new_data(struct m68k_isel *isel);
static void m68k_pair_emit1(struct m68k_isel *isel, uint32_t opcode, struct cg_operand first);
static void m68k_pair_emit2(struct m68k_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static int64_t m68k_pair_sign_extend(uint64_t value, unsigned size);
static struct cg_operand m68k_pair_word(const struct m68k_isel *isel, const struct ir_operand *operand, unsigned word);
static cg_reg m68k_pair_half(const struct m68k_isel *isel, ir_vreg vreg, unsigned word);
static void m68k_pair_put(struct m68k_isel *isel, cg_reg dst, struct cg_operand source);
static struct cg_operand m68k_pair_register(struct m68k_isel *isel, struct cg_operand source);
static void m68k_pair_chain(struct m68k_isel *isel, uint32_t opcode, cg_reg result, struct cg_operand first, struct cg_operand second);
static void m68k_pair_shift_by(struct m68k_isel *isel, uint32_t opcode, cg_reg target, unsigned count);
static cg_reg m68k_pair_widen(struct m68k_isel *isel, const struct ir_operand *operand, enum ir_type type, int is_signed);
static void m68k_pair_finish_compare(struct m68k_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch, unsigned condition);
static int m68k_is_fp_register(cg_reg reg);

/*
 * Lowers one IR function into MIR with virtual registers: the calling convention, then each instruction: 0, or -1 after a diagnostic.
 */
int
m68k_lower_function(
	struct cg_func *out,
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	struct m68k_isel isel;
	unsigned long errors_before;
	uint32_t block_count;
	uint32_t block_number;

	/* Starts the state of this function with the output, the module and no maps yet. */
	memset(&isel, 0, sizeof(isel));
	isel.out = out;
	isel.module = module;
	isel.func = func;
	isel.diag = diag;
	isel.arena = out->arena;
	isel.hidden_return = CG_REG_NONE;
	errors_before = diag->error_count;

	/* Floating point travels in data registers when the module says so. */
	if ((module->features & ZC_FEAT_SOFT_FLOAT) != 0)
		isel.soft_float = 1;

	/* The code of this target has absolute addresses only; there is no position-independent form. */
	if (module->pic) {
		zc_error(diag, NULL, "%s: position-independent code is not supported on m68k", out->name);
		return -1;
	}

	/* Counts the uses of each register, then gives every register and slot its machine form. */
	m68k_count_uses(&isel);
	m68k_map_registers(&isel);

	/* Creates the entry block and then one block for each IR block, so that IR block n is block n + 1. */
	cg_block_new(out);
	isel.block_base = 1;
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		cg_block_new(out);

	/* Copies the parameters out of the places the calling convention put them. */
	isel.current = 0;
	m68k_lower_entry(&isel);

	/* Lowers each IR block into its machine block. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		m68k_lower_block(&isel, ir_block_at(func, block_number));

	/* The pair map owns a vector that the arena does not. */
	cg_pair_map_free(&isel.pairs);

	/* Reports a function that had a form this lowering cannot do. */
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: the function is in machine form with virtual registers. */
	return 0;
}

/*
 * Reports the uses, definitions, ties, fixed registers, clobbers and terminator, call and copy flags of one MIR instruction.
 */
void
m68k_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	unsigned position;
	unsigned mask;

	/* Starts from an instruction that reads nothing, writes nothing and fixes nothing. */
	memset(info, 0, sizeof(*info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info->tied[position] = -1;

	/* Describes the instruction by its opcode. */
	switch (inst->opcode) {
	case M68K_MOVE:
	case M68K_MOVEA:
		info->flags[0] = CG_USE;
		info->flags[1] = CG_DEF;

		/* Only a full-width move between two registers may be dropped when both sides share a register. */
		if (inst->op[0].kind == CG_OPD_REG &&
		    inst->op[1].kind == CG_OPD_REG &&
		    inst->op[0].size == 4 &&
		    inst->op[1].size == 4)
			info->is_copy = 1;
		break;

	case M68K_MOVEQ:
	case M68K_LEA:
		/* The source is a constant or an address; the destination is only written. */
		info->flags[1] = CG_DEF;
		break;

	case M68K_PEA:
		/* A push names no register but the base of its memory operand. */
		break;

	case M68K_CLR:
	case M68K_ALLOCA_ADDR:
		info->flags[0] = CG_DEF;
		break;

	case M68K_ADD:
	case M68K_ADDX:
	case M68K_SUB:
	case M68K_SUBX:
	case M68K_AND:
	case M68K_OR:
	case M68K_EOR:
	case M68K_MULS:
	case M68K_MULU:
	case M68K_DIVS:
	case M68K_DIVU:
	case M68K_LSL:
	case M68K_LSR:
	case M68K_ASR:
		info->flags[0] = CG_USE;
		info->flags[1] = CG_USE | CG_DEF;
		break;

	case M68K_DIVSL:
	case M68K_DIVUL:
		/* The dividend in the third operand becomes the quotient; the remainder is written to d1. */
		info->flags[0] = CG_USE;
		info->flags[1] = CG_DEF;
		info->fixed[1] = M68K_D1;
		info->flags[2] = CG_USE | CG_DEF;
		break;

	case M68K_NOT:
	case M68K_NEG:
	case M68K_NEGX:
	case M68K_EXT:
	case M68K_EXTB:
	case M68K_SWAP:
		info->flags[0] = CG_USE | CG_DEF;
		break;

	case M68K_CMP:
	case M68K_CMPA:
		info->flags[0] = CG_USE;
		info->flags[1] = CG_USE;
		break;

	case M68K_TST:
		info->flags[0] = CG_USE;
		break;

	case M68K_SCC:
		/* Only the low byte is written, so the register keeps no value a reader may rely on. */
		info->flags[1] = CG_DEF;
		break;

	case M68K_BCC:
	case M68K_BRA:
	case M68K_JT_TARGET:
	case M68K_FBCC:
		info->is_terminator = 1;
		break;

	case M68K_JMP_TABLE:
		/* The base and the index of the memory operand are read by the jump. */
		info->is_terminator = 1;
		break;

	case M68K_BSR:
	case M68K_JSR:
		/* A call through memory reads its base; every call destroys the caller-saved registers and leaves a result in d0 and d1. */
		info->clobbers = m68k_call_clobbers;
		info->implicit_defs = m68k_call_results;
		info->is_call = 1;

		/* The call that reads the thread pointer leaves it in a0. */
		if (m68k_is_tls_call_target(&inst->op[0]))
			info->implicit_defs = m68k_tls_call_results;

		/* A result in memory is passed as an address in a0. */
		if (inst->operand_count >= 3 && inst->op[2].kind == CG_OPD_IMM && (inst->op[2].u.imm & 1) != 0)
			info->implicit_uses = m68k_hidden_pointer_use;
		break;

	case M68K_RTS:
		/* The result registers named by the mask are read by the return. */
		mask = 0;
		if (inst->operand_count >= 1 && inst->op[0].kind == CG_OPD_IMM)
			mask = (unsigned)inst->op[0].u.imm & 3U;

		info->implicit_uses = m68k_return_uses[mask];
		info->is_terminator = 1;
		break;

	case M68K_ILLEGAL:
	case M68K_LINK:
	case M68K_UNLK:
	case M68K_MOVEM:
	case M68K_SP_ADJUST:
	case M68K_FARITH:
	case M68K_FNEG:
	case M68K_FCMP:
		/* The frame, the stack pointer and the floating point temporaries are touched, but no allocated register is named. */
		break;

	case M68K_FMOVE:
	case M68K_FMOVE_FPCR:
		/* A floating point register or a data register is on one side and memory or a data register on the other. */
		info->flags[0] = CG_USE;
		info->flags[1] = CG_DEF;
		break;

	case M68K_FSCC:
		info->flags[1] = CG_DEF;
		break;

	case M68K_CAS:
		/* The compare register is read and, when the memory differs from it, written; the update register is only read. */
		info->flags[0] = CG_USE | CG_DEF;
		info->flags[1] = CG_USE;
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "unknown MIR opcode");
		break;
	}

	/* A floating point register is a temporary of one sequence, never a value the allocator keeps. */
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind != CG_OPD_REG)
			continue;

		if (m68k_is_fp_register(inst->op[position].u.reg)) {
			info->flags[position] = 0;
			info->fixed[position] = CG_REG_NONE;
		}
	}
}

/*
 * Appends the blocks one terminator can reach.
 */
void
m68k_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	uint32_t *slot;

	/* A conditional branch reaches its target; the branch after it reaches the other. */
	if (terminator->opcode == M68K_BCC || terminator->opcode == M68K_FBCC) {
		slot = zc_vec_push(succs);
		*slot = terminator->op[1].u.block;
		return;
	}

	/* A jump and a jump-table entry reach their target. */
	if (terminator->opcode == M68K_BRA || terminator->opcode == M68K_JT_TARGET) {
		slot = zc_vec_push(succs);
		*slot = terminator->op[0].u.block;
		return;
	}

	/* The jump that reads the table and the returns reach nothing themselves: the entries after the jump name the targets. */
	if (terminator->opcode == M68K_JMP_TABLE || terminator->opcode == M68K_RTS)
		return;

	/* Any other instruction is not a terminator. */
	zc_internal_error(__FILE__, __LINE__, "successors of an instruction that is not a terminator");
}

/*
 * Lowers a 64-bit ADD, SUB or NEG.
 *
 * The low halves are added or subtracted first, which leaves the carry or
 * the borrow in the X flag; the high halves are then combined with it.  A
 * negation is a negation of the low half, which leaves the borrow in X, and a
 * negation with borrow of the high half.  Only moves lie between the two
 * instructions of a chain: a move leaves X alone, so it survives the reloads
 * that register allocation may insert there.
 */
void
m68k_pair_add(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first_low;
	struct cg_operand first_high;
	struct cg_operand second_low;
	struct cg_operand second_high;
	cg_reg result_low;
	cg_reg result_high;
	uint32_t low_opcode;
	uint32_t high_opcode;

	result_low = m68k_pair_half(isel, inst->result, 0);
	result_high = m68k_pair_half(isel, inst->result, 1);
	first_low = m68k_pair_word(isel, &inst->a[0], 0);
	first_high = m68k_pair_word(isel, &inst->a[0], 1);

	/* A negation: the low half is negated, which leaves X set when it was not zero, and the high half is negated with that borrow. */
	if (inst->op == IR_NEG) {
		m68k_pair_put(isel, result_low, first_low);
		m68k_pair_put(isel, result_high, first_high);
		m68k_pair_emit1(isel, M68K_NEG, cg_opd_reg(result_low, 4));
		m68k_pair_emit1(isel, M68K_NEGX, cg_opd_reg(result_high, 4));
		return;
	}

	/* The extended forms take their source from a register only, so a constant high half is put in one before the chain starts. */
	second_low = m68k_pair_word(isel, &inst->a[1], 0);
	second_high = m68k_pair_word(isel, &inst->a[1], 1);
	second_high = m68k_pair_register(isel, second_high);

	/* The low halves use the plain instruction and the high halves the one that reads the carry or the borrow. */
	low_opcode = M68K_ADD;
	high_opcode = M68K_ADDX;
	if (inst->op == IR_SUB) {
		low_opcode = M68K_SUB;
		high_opcode = M68K_SUBX;
	}

	m68k_pair_chain(isel, low_opcode, result_low, first_low, second_low);
	m68k_pair_chain(isel, high_opcode, result_high, first_high, second_high);
}

/*
 * Lowers a 64-bit SHL, LSHR or ASHR by a constant count.
 *
 * A count below 32 moves the bits that cross the halves through a temporary
 * and or-s them in; a count of 32 or more moves one half into the other and
 * shifts what is left, and the vacated half is zero (or the sign for an
 * arithmetic right shift).  A count above 8 is held in a register, since the
 * shift instructions take an immediate of 1 to 8 only.
 */
void
m68k_pair_shift_imm(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first_low;
	struct cg_operand first_high;
	cg_reg result_low;
	cg_reg result_high;
	cg_reg crossing;
	unsigned count;

	result_low = m68k_pair_half(isel, inst->result, 0);
	result_high = m68k_pair_half(isel, inst->result, 1);
	first_low = m68k_pair_word(isel, &inst->a[0], 0);
	first_high = m68k_pair_word(isel, &inst->a[0], 1);
	count = (unsigned)(inst->a[1].u.imm & 63U);

	/* A shift by nothing is the copy. */
	if (count == 0) {
		m68k_pair_put(isel, result_low, first_low);
		m68k_pair_put(isel, result_high, first_high);
		return;
	}

	/* A left shift below 32: the bits that leave the low half enter the high half. */
	if (inst->op == IR_SHL && count < 32) {
		crossing = m68k_pair_new_data(isel);
		m68k_pair_put(isel, crossing, first_low);
		m68k_pair_shift_by(isel, M68K_LSR, crossing, 32 - count);
		m68k_pair_put(isel, result_high, first_high);
		m68k_pair_shift_by(isel, M68K_LSL, result_high, count);
		m68k_pair_emit2(isel, M68K_OR, cg_opd_reg(crossing, 4), cg_opd_reg(result_high, 4));
		m68k_pair_put(isel, result_low, first_low);
		m68k_pair_shift_by(isel, M68K_LSL, result_low, count);
		return;
	}

	/* A left shift of 32 or more: the low half becomes the high half, shifted by the rest, and the low half is zero. */
	if (inst->op == IR_SHL) {
		m68k_pair_put(isel, result_high, first_low);
		if (count > 32)
			m68k_pair_shift_by(isel, M68K_LSL, result_high, count - 32);

		m68k_pair_put(isel, result_low, cg_opd_imm(0, 4));
		return;
	}

	/* A right shift below 32: the bits that leave the high half enter the low half. */
	if (count < 32) {
		crossing = m68k_pair_new_data(isel);
		m68k_pair_put(isel, crossing, first_high);
		m68k_pair_shift_by(isel, M68K_LSL, crossing, 32 - count);
		m68k_pair_put(isel, result_low, first_low);
		m68k_pair_shift_by(isel, M68K_LSR, result_low, count);
		m68k_pair_emit2(isel, M68K_OR, cg_opd_reg(crossing, 4), cg_opd_reg(result_low, 4));
		m68k_pair_put(isel, result_high, first_high);
		if (inst->op == IR_LSHR)
			m68k_pair_shift_by(isel, M68K_LSR, result_high, count);
		else
			m68k_pair_shift_by(isel, M68K_ASR, result_high, count);

		return;
	}

	/* A right shift of 32 or more: the high half becomes the low half, shifted by the rest. */
	m68k_pair_put(isel, result_low, first_high);
	if (count > 32) {
		if (inst->op == IR_LSHR)
			m68k_pair_shift_by(isel, M68K_LSR, result_low, count - 32);
		else
			m68k_pair_shift_by(isel, M68K_ASR, result_low, count - 32);
	}

	/* The high half is zero, or the sign of the old high half for an arithmetic shift. */
	if (inst->op == IR_LSHR) {
		m68k_pair_put(isel, result_high, cg_opd_imm(0, 4));
		return;
	}

	m68k_pair_put(isel, result_high, first_high);
	m68k_pair_shift_by(isel, M68K_ASR, result_high, 31);
}

/*
 * Lowers a 64-bit comparison, fused with the branch that follows it when there is one.
 *
 * Equality is the exclusive or of each pair of halves, or-ed together: zero
 * when the values are equal.  An order is the borrow out of the subtraction
 * of the whole values, which a subtraction of the low halves followed by a
 * subtraction with borrow of the high halves leaves in the flags; a
 * "greater" condition is the "less" one with the operands exchanged.  The
 * zero flag of a subtraction with borrow is not the zero of the whole
 * result, so only equality is read from the exclusive or.
 */
void
m68k_pair_compare(
	struct m68k_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	struct cg_operand first_low;
	struct cg_operand first_high;
	struct cg_operand second_low;
	struct cg_operand second_high;
	struct cg_operand swap;
	cg_reg low_work;
	cg_reg high_work;
	unsigned condition;
	int exchange;

	first_low = m68k_pair_word(isel, &inst->a[0], 0);
	first_high = m68k_pair_word(isel, &inst->a[0], 1);
	second_low = m68k_pair_word(isel, &inst->a[1], 0);
	second_high = m68k_pair_word(isel, &inst->a[1], 1);

	/* Picks the condition the flags will be read with, and whether the operands are exchanged to reach it. */
	exchange = 0;
	switch (inst->cond) {
	case IR_EQ:
		condition = M68K_CC_EQ;
		break;

	case IR_NE:
		condition = M68K_CC_NE;
		break;

	case IR_SLT:
		condition = M68K_CC_LT;
		break;

	case IR_SGT:
		condition = M68K_CC_LT;
		exchange = 1;
		break;

	case IR_SGE:
		condition = M68K_CC_GE;
		break;

	case IR_SLE:
		condition = M68K_CC_GE;
		exchange = 1;
		break;

	case IR_ULT:
		condition = M68K_CC_CS;
		break;

	case IR_UGT:
		condition = M68K_CC_CS;
		exchange = 1;
		break;

	case IR_UGE:
		condition = M68K_CC_CC;
		break;

	case IR_ULE:
		condition = M68K_CC_CC;
		exchange = 1;
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "64-bit comparison with a floating condition");
		condition = M68K_CC_EQ;
		break;
	}

	/* Equality is symmetric, so a constant goes second where the instructions take it. */
	if ((inst->cond == IR_EQ || inst->cond == IR_NE) && first_low.kind == CG_OPD_IMM && second_low.kind != CG_OPD_IMM)
		exchange = 1;

	if (exchange) {
		swap = first_low;
		first_low = second_low;
		second_low = swap;
		swap = first_high;
		first_high = second_high;
		second_high = swap;
	}

	if (inst->cond == IR_EQ || inst->cond == IR_NE) {
		/* The halves differ in the bits where their exclusive or is set; the or of the two is zero when none differs. */
		low_work = m68k_pair_new_data(isel);
		high_work = m68k_pair_new_data(isel);
		m68k_pair_put(isel, low_work, first_low);
		m68k_pair_emit2(isel, M68K_EOR, second_low, cg_opd_reg(low_work, 4));
		m68k_pair_put(isel, high_work, first_high);
		m68k_pair_emit2(isel, M68K_EOR, second_high, cg_opd_reg(high_work, 4));
		m68k_pair_emit2(isel, M68K_OR, cg_opd_reg(high_work, 4), cg_opd_reg(low_work, 4));
	} else {
		/* The subtraction with borrow takes its source from a register only; a constant high half is put in one first. */
		second_high = m68k_pair_register(isel, second_high);

		/* Subtracts the low halves, then the high halves with the borrow; only the flags are kept. */
		low_work = m68k_pair_new_data(isel);
		high_work = m68k_pair_new_data(isel);
		m68k_pair_put(isel, low_work, first_low);
		m68k_pair_emit2(isel, M68K_SUB, second_low, cg_opd_reg(low_work, 4));
		m68k_pair_put(isel, high_work, first_high);
		m68k_pair_emit2(isel, M68K_SUBX, second_high, cg_opd_reg(high_work, 4));
	}

	m68k_pair_finish_compare(isel, inst, next, condition);
}

/*
 * Lowers a 64-bit SEXT, ZEXT or TRUNC.
 *
 * A source narrower than 32 bits is extended to 32 first; the high half of a
 * sign extension is the sign of the low half spread by an arithmetic shift
 * of 31, and that of a zero extension is zero.
 */
void
m68k_pair_extend(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	cg_reg result;
	cg_reg result_low;
	cg_reg result_high;
	cg_reg wide;
	unsigned from_size;
	uint64_t bits;
	int is_signed;

	/* A truncation keeps the low half. */
	if (inst->op == IR_TRUNC) {
		result = isel->vreg_map[inst->result];
		source = m68k_pair_word(isel, &inst->a[0], 0);
		m68k_pair_put(isel, result, source);
		return;
	}

	result_low = m68k_pair_half(isel, inst->result, 0);
	result_high = m68k_pair_half(isel, inst->result, 1);
	from_size = ir_type_size(inst->from_type);
	is_signed = 0;
	if (inst->op == IR_SEXT)
		is_signed = 1;

	/* A constant is extended here, and moved into the two halves. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		bits = inst->a[0].u.imm;
		if (is_signed)
			bits = (uint64_t)m68k_pair_sign_extend(bits, from_size);
		else if (from_size < 8)
			bits &= ((uint64_t)1 << (from_size * 8)) - 1;

		m68k_pair_put(isel, result_low, cg_opd_imm(m68k_pair_sign_extend(bits & 0xffffffffU, 4), 4));
		m68k_pair_put(isel, result_high, cg_opd_imm(m68k_pair_sign_extend((bits >> 32) & 0xffffffffU, 4), 4));
		return;
	}

	/* A source narrower than a word is extended to one in a register of its own. */
	if (from_size < 4) {
		wide = m68k_pair_widen(isel, &inst->a[0], inst->from_type, is_signed);
		source = cg_opd_reg(wide, 4);
	} else {
		source = cg_opd_reg(isel->vreg_map[inst->a[0].u.vreg], 4);
	}

	/* The low half is the source; the high half is its sign or zero. */
	m68k_pair_put(isel, result_low, source);
	if (is_signed) {
		m68k_pair_put(isel, result_high, source);
		m68k_pair_shift_by(isel, M68K_ASR, result_high, 31);
	} else {
		m68k_pair_put(isel, result_high, cg_opd_imm(0, 4));
	}
}

/* Returns a new virtual register of the data class. */
static cg_reg
m68k_pair_new_data(
	struct m68k_isel *isel)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, M68K_CLASS_DATA);

	/* Succeeded: the new register. */
	return reg;
}

/* Appends an instruction of one operand to the block being lowered. */
static void
m68k_pair_emit1(
	struct m68k_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, opcode, 1, NULL);
	inst->op[0] = first;
}

/* Appends an instruction of two operands to the block being lowered. */
static void
m68k_pair_emit2(
	struct m68k_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, opcode, 2, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Extends the low size bytes of value to a signed 64-bit value. */
static int64_t
m68k_pair_sign_extend(
	uint64_t value,
	unsigned size)
{
	uint64_t mask;
	uint64_t sign;
	unsigned bits;

	/* A full-width value is its own signed form. */
	if (size >= 8)
		return (int64_t)value;

	/* Keeps the low bits and extends the top one of them. */
	bits = size * 8;
	mask = ((uint64_t)1 << bits) - 1;
	sign = (uint64_t)1 << (bits - 1);
	value &= mask;
	if ((value & sign) != 0)
		return -(int64_t)((mask + 1) - value);

	/* Succeeded: the value is non-negative in its width. */
	return (int64_t)value;
}

/* Returns half number word (0 is the low one) of a 64-bit IR value as a register or a constant. */
static struct cg_operand
m68k_pair_word(
	const struct m68k_isel *isel,
	const struct ir_operand *operand,
	unsigned word)
{
	struct cg_operand value;
	uint64_t bits;

	/* A register of the function is its pair. */
	if (operand->kind == IR_OPD_VREG) {
		value = cg_opd_reg(m68k_pair_half(isel, operand->u.vreg, word), 4);
		return value;
	}

	/* A constant is cut in two words, each a signed 32-bit value. */
	if (operand->kind != IR_OPD_IMM)
		zc_internal_error(__FILE__, __LINE__, "64-bit operand that is neither a register nor a constant");

	bits = operand->u.imm;
	if (word != 0)
		bits >>= 32;

	value = cg_opd_imm(m68k_pair_sign_extend(bits & 0xffffffffU, 4), 4);

	/* Succeeded: the word of the constant. */
	return value;
}

/* Returns the register of half number word (0 is the low one) of a 64-bit IR register. */
static cg_reg
m68k_pair_half(
	const struct m68k_isel *isel,
	ir_vreg vreg,
	unsigned word)
{
	struct cg_pair pair;

	/* Looks the halves up in the map made for the function. */
	pair = cg_pair_of(&isel->pairs, vreg);
	if (word == 0)
		return pair.low;

	/* Succeeded: the high half. */
	return pair.high;
}

/* Puts a register or a constant into a data register unless it is there already; a move leaves X alone. */
static void
m68k_pair_put(
	struct m68k_isel *isel,
	cg_reg dst,
	struct cg_operand source)
{
	/* A small constant is a quick move, a larger one an immediate long move. */
	if (source.kind == CG_OPD_IMM) {
		if (source.u.imm >= -128 && source.u.imm <= 127)
			m68k_pair_emit2(isel, M68K_MOVEQ, source, cg_opd_reg(dst, 4));
		else
			m68k_pair_emit2(isel, M68K_MOVE, source, cg_opd_reg(dst, 4));

		return;
	}

	/* A register is moved unless it is the destination itself. */
	if (source.u.reg != dst)
		m68k_pair_emit2(isel, M68K_MOVE, cg_opd_reg(source.u.reg, 4), cg_opd_reg(dst, 4));
}

/* Returns a source as a register operand, putting a constant in a new register. */
static struct cg_operand
m68k_pair_register(
	struct m68k_isel *isel,
	struct cg_operand source)
{
	cg_reg temporary;

	/* A register is what is wanted. */
	if (source.kind != CG_OPD_IMM)
		return source;

	/* A constant goes into a register of its own. */
	temporary = m68k_pair_new_data(isel);
	m68k_pair_put(isel, temporary, source);

	/* Succeeded: the register that holds the constant. */
	return cg_opd_reg(temporary, 4);
}

/*
 * Lowers one half of a carry chain: copies the first operand into the result
 * and operates on it with the second.  When the second operand is the result
 * register itself, the operation is done in a new register and moved after.
 * Only moves are added, so the carry of the other half survives.
 */
static void
m68k_pair_chain(
	struct m68k_isel *isel,
	uint32_t opcode,
	cg_reg result,
	struct cg_operand first,
	struct cg_operand second)
{
	cg_reg target;
	int first_is_target;

	target = result;
	first_is_target = 0;
	if (first.kind == CG_OPD_REG && first.u.reg == result)
		first_is_target = 1;

	/* The copy of the first operand into the result would destroy a second operand that lives there. */
	if (second.kind == CG_OPD_REG && second.u.reg == result && !first_is_target)
		target = m68k_pair_new_data(isel);

	/* Puts the first operand in the target unless it is there already, then operates on it. */
	m68k_pair_put(isel, target, first);
	m68k_pair_emit2(isel, opcode, second, cg_opd_reg(target, 4));

	/* Moves the answer to the result when it was made elsewhere. */
	if (target != result)
		m68k_pair_emit2(isel, M68K_MOVE, cg_opd_reg(target, 4), cg_opd_reg(result, 4));
}

/* Shifts a register by a constant count of 1 or more: an immediate of up to 8, else a count held in a register. */
static void
m68k_pair_shift_by(
	struct m68k_isel *isel,
	uint32_t opcode,
	cg_reg target,
	unsigned count)
{
	cg_reg counter;

	/* A small count is part of the instruction. */
	if (count <= M68K_SHIFT_IMMEDIATE_LIMIT) {
		m68k_pair_emit2(isel, opcode, cg_opd_imm((int64_t)count, 1), cg_opd_reg(target, 4));
		return;
	}

	/* A larger count is made in a register first. */
	counter = m68k_pair_new_data(isel);
	m68k_pair_emit2(isel, M68K_MOVEQ, cg_opd_imm((int64_t)count, 4), cg_opd_reg(counter, 4));
	m68k_pair_emit2(isel, opcode, cg_opd_reg(counter, 4), cg_opd_reg(target, 4));
}

/* Widens a narrow integer to 32 bits in a new register, by sign or zero extension. */
static cg_reg
m68k_pair_widen(
	struct m68k_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	int is_signed)
{
	cg_reg wide;
	cg_reg source;
	unsigned size;

	size = ir_type_size(type);
	wide = m68k_pair_new_data(isel);
	source = isel->vreg_map[operand->u.vreg];

	/* Copies the register, then extends it where it is. */
	m68k_pair_emit2(isel, M68K_MOVE, cg_opd_reg(source, 4), cg_opd_reg(wide, 4));
	if (is_signed && size == 2)
		m68k_pair_emit1(isel, M68K_EXT, cg_opd_reg(wide, 4));
	else if (is_signed)
		m68k_pair_emit1(isel, M68K_EXTB, cg_opd_reg(wide, 4));
	else
		m68k_pair_emit2(isel, M68K_AND, cg_opd_imm((int64_t)(((uint64_t)1 << (size * 8)) - 1), 4), cg_opd_reg(wide, 4));

	/* Succeeded: the 32-bit register. */
	return wide;
}

/* Ends a comparison: a pair of branches when a branch is fused, else the 0 or 1 made from the flags. */
static void
m68k_pair_finish_compare(
	struct m68k_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch,
	unsigned condition)
{
	cg_reg result;

	/* A fused branch jumps on the flags; the blocks follow the entry block. */
	if (branch != NULL) {
		m68k_pair_emit2(isel, M68K_BCC, cg_opd_imm((int64_t)condition, 4), cg_opd_block(branch->a[1].u.block + isel->block_base));
		m68k_pair_emit1(isel, M68K_BRA, cg_opd_block(branch->a[2].u.block + isel->block_base));
		return;
	}

	/* Any other comparison sets a byte from the flags and keeps its lowest bit. */
	result = isel->vreg_map[inst->result];
	m68k_pair_emit2(isel, M68K_SCC, cg_opd_imm((int64_t)condition, 4), cg_opd_reg(result, 1));
	m68k_pair_emit2(isel, M68K_AND, cg_opd_imm(1, 4), cg_opd_reg(result, 4));
}

/* Tells whether a register number is a floating point register or the floating point control register. */
static int
m68k_is_fp_register(
	cg_reg reg)
{
	/* The floating point registers follow the address registers in the numbering. */
	if (reg >= M68K_FP0 && reg < M68K_REG_LIMIT)
		return 1;

	return 0;
}

/* Tells whether a type lives in a register pair when floating point is done by the FPU: only a 64-bit integer does. */
static int
m68k_is_pair_hard(
	enum ir_type type)
{
	/* Only the 64-bit integer is split in two registers. */
	if (type == IR_I64)
		return 1;

	return 0;
}

/* Tells whether a type lives in a register pair when floating point is done in software: a 64-bit integer or a double. */
static int
m68k_is_pair_soft(
	enum ir_type type)
{
	/* A 64-bit integer is split in two registers. */
	if (type == IR_I64)
		return 1;

	/* A double is two integer words. */
	if (type == IR_F64)
		return 1;

	return 0;
}

/* Returns how many words of 32 bits a value of a type takes: two for 64 bits, else one. */
static unsigned
m68k_word_count(
	enum ir_type type)
{
	/* A 64-bit integer and a double take two words. */
	if (type == IR_I64 || type == IR_F64)
		return 2;

	return 1;
}

/*
 * Returns the byte offset in memory of word number word (0 is the low one) of
 * a value of a type: the machine is big endian, so the high word of a value
 * of two words comes first.
 */
static int64_t
m68k_word_offset(
	enum ir_type type,
	unsigned word)
{
	unsigned words;

	/* A value of one word is that word. */
	words = m68k_word_count(type);
	if (words == 1)
		return 0;

	/* The low word of a pair follows the high one. */
	if (word == 0)
		return 4;

	return 0;
}

/* Tells whether a value of a type lives in a frame slot: a float or double when the FPU does the floating point. */
static int
m68k_in_fp_slot(
	const struct m68k_isel *isel,
	enum ir_type type)
{
	/* With software floating point the values are in data registers. */
	if (isel->soft_float)
		return 0;

	/* The floating point registers are free between instructions, so a value waits in memory. */
	if (type == IR_F32 || type == IR_F64)
		return 1;

	return 0;
}

/* Adds one operand's register to the use counts. */
static void
m68k_note_use(
	unsigned *use_count,
	const struct ir_operand *operand)
{
	/* Only a register operand is a use of a register. */
	if (operand->kind == IR_OPD_VREG)
		use_count[operand->u.vreg]++;
}

/* Returns whether an IR slot is aligned to more than the frame keeps, so its address is rounded up where it is used. */
static int
m68k_slot_overaligned(
	const struct m68k_isel *isel,
	uint32_t ir_slot)
{
	const struct ir_slot *slot;

	/* A slot that has no place in the frame has no address to round. */
	slot = ir_slot_at(isel->func, ir_slot);
	if (slot->size == 0)
		return 0;

	/* Succeeded: whether the alignment is more than the frame keeps. */
	return slot->align > M68K_SLOT_ALIGN;
}

/*
 * Puts the address of an over-aligned slot, rounded up to its alignment, in a data register.
 *
 * The slot has the alignment less 2 bytes more than its size, and its start is a multiple of 2, so the
 * rounded address plus the size stays inside the slot.
 */
static void
m68k_round_slot_address(
	struct m68k_isel *isel,
	uint32_t ir_slot,
	cg_reg result)
{
	const struct ir_slot *slot;
	cg_reg address;

	/* The start of the slot. */
	slot = ir_slot_at(isel->func, ir_slot);
	address = m68k_new_address(isel);
	m68k_emit2(isel, M68K_LEA, cg_opd_slot((uint32_t)isel->slot_map[ir_slot], 0, 4), cg_opd_reg(address, 4));
	m68k_emit2(isel, M68K_MOVE, cg_opd_reg(address, 4), cg_opd_reg(result, 4));

	/* Rounds it up to the alignment. */
	m68k_emit2(isel, M68K_ADD, cg_opd_imm((int64_t)slot->align - 1, 4), cg_opd_reg(result, 4));
	m68k_emit2(isel, M68K_AND, cg_opd_imm(-(int64_t)slot->align, 4), cg_opd_reg(result, 4));
}

/* Tells whether a definition can be folded into the address of the one load or store that uses it. */
static int
m68k_foldable_address(
	const struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_symbol *symbol;

	/* The address of a slot is a constant offset from the frame, unless the slot's address has to be rounded up. */
	if (inst->op == IR_SLOTADDR)
		return !m68k_slot_overaligned(isel, inst->slot);

	/* Anything else must be the address of a symbol that is not thread-local: it is an absolute address. */
	if (inst->op != IR_GLOBALADDR)
		return 0;

	if (inst->a[0].kind != IR_OPD_GLOBAL)
		return 0;

	symbol = ir_symbol_at(isel->module, inst->a[0].u.global.symbol);
	if (symbol->thread_local)
		return 0;

	/* Succeeded: the address is a constant of the link. */
	return 1;
}

/* Counts the uses of every IR register of the function and finds the addresses that fold into a load or store. */
static void
m68k_count_uses(
	struct m68k_isel *isel)
{
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_param *param;
	unsigned *definition_count;
	const struct ir_inst **definition;
	uint32_t *definition_block;
	size_t register_total;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned number;
	unsigned operand_number;
	ir_vreg address;
	int foldable;

	func = isel->func;
	register_total = (size_t)func->vreg_count + 1;

	/* Makes the tables indexed by IR register. */
	isel->use_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	isel->folded_address = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	definition = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_block = zc_arena_alloc(isel->arena, register_total * sizeof(uint32_t), sizeof(uint32_t));

	/* A scalar parameter is defined at the entry. */
	for (number = 0;
	     number < func->params.count;
	     number++) {
		param = ir_param_at(func, number);
		if (param->type != IR_BLK)
			definition_count[param->vreg]++;
	}

	/* Counts every use and every definition. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);

			/* The three operands of the instruction. */
			for (operand_number = 0;
			     operand_number < 3;
			     operand_number++)
				m68k_note_use(isel->use_count, &inst->a[operand_number]);

			/* A call also reads its callee, its arguments and the address its result goes to. */
			if (inst->op == IR_CALL) {
				m68k_note_use(isel->use_count, &inst->call->callee);
				m68k_note_use(isel->use_count, &inst->call->ret_address);
				for (number = 0;
				     number < inst->call->arg_count;
				     number++)
					m68k_note_use(isel->use_count, &inst->call->args[number].value);
			}

			/* Remembers where the register is defined. */
			if (inst->result != 0) {
				definition_count[inst->result]++;
				definition[inst->result] = inst;
				definition_block[inst->result] = block_number;
			}
		}
	}

	/* A register defined once, in the block that uses it once as the address of a load or store, needs no register of its own. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op != IR_LOAD && inst->op != IR_STORE)
				continue;

			if (inst->a[0].kind != IR_OPD_VREG)
				continue;

			address = inst->a[0].u.vreg;
			if (definition[address] == NULL)
				continue;

			if (definition_count[address] != 1 || isel->use_count[address] != 1)
				continue;

			if (definition_block[address] != block_number)
				continue;

			foldable = m68k_foldable_address(isel, definition[address]);
			if (foldable)
				isel->folded_address[address] = definition[address];
		}
	}
}

/* Gives every IR register its machine form (a register, a pair or a slot) and every IR slot a machine slot. */
static void
m68k_map_registers(
	struct m68k_isel *isel)
{
	const struct ir_func *func;
	const struct ir_slot *ir_slot;
	enum ir_type type;
	size_t register_total;
	uint64_t slot_size;
	uint32_t slot_count;
	uint32_t slot_number;
	uint32_t register_number;
	unsigned slot_align;
	int in_pair;
	int in_slot;

	func = isel->func;
	register_total = (size_t)func->vreg_count + 1;
	slot_count = (uint32_t)func->slots.count;

	/* Makes the maps; a register that lives in a pair or a slot has no entry in the register map. */
	isel->vreg_map = zc_arena_alloc(isel->arena, register_total * sizeof(cg_reg), sizeof(cg_reg));
	isel->fp_slot = zc_arena_alloc(isel->arena, register_total * sizeof(int32_t), sizeof(int32_t));
	isel->slot_map = zc_arena_alloc(isel->arena, ((size_t)slot_count + 1) * sizeof(int32_t), sizeof(int32_t));

	/* Gives the 64-bit values their two halves, and those of a double too when floating point is in software. */
	if (isel->soft_float)
		cg_pair_map_init(&isel->pairs, isel->out, func, M68K_CLASS_DATA, m68k_is_pair_soft);
	else
		cg_pair_map_init(&isel->pairs, isel->out, func, M68K_CLASS_DATA, m68k_is_pair_hard);

	/* Creates the frame slots first and in order, so that IR slot n is machine slot n. */
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++) {
		ir_slot = ir_slot_at(func, slot_number);
		slot_size = ir_slot->size;
		slot_align = ir_slot->align;

		/* a6 is only a multiple of 2, so a slot aligned to more than 4 gets room to round its address up to the alignment. */
		if (slot_align > M68K_SLOT_ALIGN && slot_size != 0) {
			slot_size += slot_align - 2;
			slot_align = M68K_SLOT_ALIGN;
		}

		isel->slot_map[slot_number] = (int32_t)cg_slot_new(isel->out, slot_size, slot_align);

		/* The object's scope decides which other slots may share its bytes. */
		cg_slot_at(isel->out, (uint32_t)isel->slot_map[slot_number])->scope = ir_slot->scope;
	}

	/* Gives each register of the function its form. */
	for (register_number = 1;
	     register_number <= func->vreg_count;
	     register_number++) {
		type = ir_vreg_type(func, register_number);
		isel->fp_slot[register_number] = -1;

		/* A register in a pair has its halves already. */
		in_pair = cg_pair_is(&isel->pairs, register_number);
		if (in_pair)
			continue;

		/* A value the FPU works on waits in a slot of its own. */
		in_slot = m68k_in_fp_slot(isel, type);
		if (in_slot) {
			isel->fp_slot[register_number] = (int32_t)cg_slot_new(isel->out, M68K_FP_SLOT_SIZE, M68K_WORD);
			continue;
		}

		/* Every other value that fits a word is one data register. */
		switch (type) {
		case IR_I8:
		case IR_I16:
		case IR_I32:
		case IR_F32:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, M68K_CLASS_DATA);
			break;

		default:
			zc_internal_error(__FILE__, __LINE__, "register of a type m68k has no register for");
			break;
		}
	}
}

/* Lowers the entry: the hidden result pointer and the parameters from their places on the caller's stack. */
static void
m68k_lower_entry(
	struct m68k_isel *isel)
{
	const struct ir_func *func;
	const struct ir_param *param;
	const struct m68k_arg_loc *loc;
	struct cg_operand source;
	struct cg_operand object;
	unsigned count;
	unsigned number;
	cg_reg base;
	cg_reg rounded;

	func = isel->func;
	count = (unsigned)func->params.count;

	/* Lays out the parameters as a caller would have placed them. */
	m68k_layout_params(isel->module, func, isel->arena, &isel->params);

	/* A result in memory comes with its address in a0; keep it for the return, since a0 does not survive a call. */
	if (isel->params.ret.by_hidden_pointer) {
		isel->hidden_return = m68k_new_address(isel);
		m68k_emit2(isel, M68K_MOVEA, cg_opd_reg(M68K_A0, 4), cg_opd_reg(isel->hidden_return, 4));
	}

	/* Copies each parameter from its place on the caller's stack. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];
		source = cg_opd_mem(M68K_A6, CG_REG_NONE, 1, M68K_ARGUMENT_OFFSET + (int64_t)loc->stack_offset + (int64_t)loc->value_offset, 4);

		/* An aggregate parameter is rebuilt in its slot; the caller's copy is not ours to keep. */
		if (param->type == IR_BLK) {
			if (m68k_slot_overaligned(isel, param->slot)) {
				rounded = m68k_new_data(isel);
				m68k_round_slot_address(isel, param->slot, rounded);
				base = m68k_new_address(isel);
				m68k_emit2(isel, M68K_MOVEA, cg_opd_reg(rounded, 4), cg_opd_reg(base, 4));
				object = cg_opd_mem(base, CG_REG_NONE, 1, 0, 4);
			} else {
				object = cg_opd_slot((uint32_t)isel->slot_map[param->slot], 0, 4);
			}

			m68k_copy_memory(isel, &object, &source, param->agg->size, param->agg->align);
			continue;
		}

		/* A scalar is loaded into the registers or the slot its register lives in. */
		m68k_load_value(isel, param->type, param->vreg, &source);
	}

	/* Goes on to the first IR block. */
	m68k_emit1(isel, M68K_BRA, cg_opd_block(isel->block_base));
}

/* Lowers one IR block. */
static void
m68k_lower_block(
	struct m68k_isel *isel,
	const struct ir_block *block)
{
	const struct ir_inst *inst;
	const struct ir_inst *next;
	uint32_t inst_count;
	uint32_t inst_number;
	int fused;

	/* The instructions of this block go to its machine block. */
	isel->current = m68k_ir_block(isel, block->index);
	inst_count = ir_inst_count(block);

	/* Lowers the instructions in order; a comparison that fuses with the branch after it takes the branch with it. */
	for (inst_number = 0;
	     inst_number < inst_count;
	     inst_number++) {
		inst = ir_inst_at(block, inst_number);
		next = NULL;
		if (inst_number + 1 < inst_count)
			next = ir_inst_at(block, inst_number + 1);

		m68k_lower_inst(isel, inst, next);

		fused = m68k_branch_fused(isel, inst, next);
		if (fused)
			inst_number++;
	}
}

/*
 * Lowers one IR instruction, fusing it with the next one when they combine.
 *
 * A comparison fuses with the conditional branch after it when it is the
 * only user of the comparison's result; the lowering of the comparison then
 * writes the branch too, and the caller skips the branch.
 */
static void
m68k_lower_inst(
	struct m68k_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	const struct ir_inst *branch;
	struct cg_operand destination;
	struct cg_operand source;
	cg_reg result;
	cg_reg address;
	int fused;

	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_COPY:
		m68k_lower_copy(isel, inst);
		break;

	case IR_CONST:
		m68k_lower_constant(isel, inst);
		break;

	case IR_SLOTADDR:
		/* An address folded into its load or store makes no instruction; any other is made in an address register and copied. */
		if (isel->folded_address[inst->result] == NULL) {
			result = isel->vreg_map[inst->result];
			if (m68k_slot_overaligned(isel, inst->slot)) {
				m68k_round_slot_address(isel, inst->slot, result);
			} else {
				address = m68k_new_address(isel);
				m68k_emit2(isel, M68K_LEA, cg_opd_slot((uint32_t)isel->slot_map[inst->slot], 0, 4), cg_opd_reg(address, 4));
				m68k_emit2(isel, M68K_MOVE, cg_opd_reg(address, 4), cg_opd_reg(result, 4));
			}
		}
		break;

	case IR_GLOBALADDR:
		if (isel->folded_address[inst->result] == NULL) {
			result = isel->vreg_map[inst->result];
			m68k_lower_global_address(isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		}
		break;

	case IR_ADD:
	case IR_SUB:
		if (inst->type == IR_I64)
			m68k_pair_add(isel, inst);
		else
			m68k_lower_binary(isel, inst);
		break;

	case IR_AND:
	case IR_OR:
	case IR_XOR:
		if (inst->type == IR_I64)
			m68k_lower_pair_logic(isel, inst);
		else
			m68k_lower_binary(isel, inst);
		break;

	case IR_MUL:
		m68k_lower_multiply(isel, inst);
		break;

	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
		m68k_lower_division(isel, inst);
		break;

	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		m68k_lower_shift(isel, inst);
		break;

	case IR_NEG:
	case IR_NOT:
		if (inst->type == IR_I64 && inst->op == IR_NEG)
			m68k_pair_add(isel, inst);
		else if (inst->type == IR_I64)
			m68k_lower_pair_logic(isel, inst);
		else
			m68k_lower_unary(isel, inst);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		m68k_lower_float(isel, inst, NULL);
		break;

	case IR_FCMP:
		branch = NULL;
		fused = m68k_branch_fused(isel, inst, next);
		if (fused)
			branch = next;
		m68k_lower_float(isel, inst, branch);
		break;

	case IR_ICMP:
		branch = NULL;
		fused = m68k_branch_fused(isel, inst, next);
		if (fused)
			branch = next;
		m68k_lower_icmp(isel, inst, branch);
		break;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
		m68k_lower_int_conversion(isel, inst);
		break;

	case IR_LOAD:
		m68k_lower_load(isel, inst);
		break;

	case IR_STORE:
		m68k_lower_store(isel, inst);
		break;

	case IR_MEMCPY:
		m68k_lower_memcpy(isel, inst);
		break;

	case IR_MEMSET:
		m68k_lower_memset(isel, inst);
		break;

	case IR_ALLOCA:
		m68k_lower_alloca(isel, inst);
		break;

	case IR_STACKSAVE:
		/* The position is the value of the stack pointer, which later allocations move down. */
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(M68K_A7, 4), cg_opd_reg(isel->vreg_map[inst->result], 4));
		break;

	case IR_FRAMEADDR:
	case IR_RETADDR:
		zc_error(isel->diag, &inst->loc, "%s is not supported on this target",
			inst->op == IR_FRAMEADDR ? "__builtin_frame_address" : "__builtin_return_address");
		break;

	case IR_STACKRESTORE:
		/* The saved position is a register of the function (or a constant a test supplies). */
		source = m68k_register_value(isel, &inst->a[0], IR_I32);
		m68k_emit2(isel, M68K_MOVEA, source, cg_opd_reg(M68K_A7, 4));
		isel->out->needs_frame_pointer = 1;
		break;

	case IR_CALL:
		m68k_lower_call(isel, inst);
		break;

	case IR_VASTART:
		m68k_lower_vastart(isel, inst);
		break;

	case IR_VAARG:
		m68k_lower_vaarg(isel, inst);
		break;

	case IR_VACOPY:
		/* The two va_list objects are plain pointers. */
		destination = m68k_address(isel, &inst->a[0], 0, M68K_WORD);
		source = m68k_address(isel, &inst->a[1], 0, M68K_WORD);
		m68k_copy_inline(isel, &destination, &source, M68K_WORD, 2);
		break;

	case IR_VAEND:
		/* The argument area needs no release. */
		break;

	case IR_BR:
	case IR_CBR:
	case IR_UNREACHABLE:
		m68k_lower_branch(isel, inst);
		break;

	case IR_SWITCH:
		m68k_lower_switch(isel, inst);
		break;

	case IR_RET:
		m68k_lower_return(isel, inst);
		break;

	case IR_ATOMIC_LOAD:
		m68k_lower_atomic_load(isel, inst);
		break;

	case IR_ATOMIC_STORE:
		m68k_lower_atomic_store(isel, inst);
		break;

	case IR_ATOMIC_RMW:
		m68k_lower_atomic_rmw(isel, inst);
		break;

	case IR_CMPXCHG:
		m68k_lower_cmpxchg(isel, inst);
		break;

	case IR_FENCE:
		/* The only processor of a zedBSD m68k machine sees its own accesses in program order, so no fence has an instruction. */
		break;

	default:
		m68k_lower_unsupported(isel, inst);
		break;
	}
}

/* Returns the access size of an atomic instruction in bytes; a type wider than a word was made a call before selection. */
static unsigned
m68k_atomic_size(
	const struct ir_inst *inst)
{
	/* The compare and swap instruction reaches a byte, a half and a word. */
	if (inst->type != IR_I8 && inst->type != IR_I16 && inst->type != IR_I32)
		zc_internal_error(__FILE__, __LINE__, "atomic access of a type that is not a call and not one word or less");

	/* Succeeded: 1, 2 or 4. */
	return ir_type_size(inst->type);
}

/*
 * Returns the memory operand of an atomic access: the object through an address register.
 *
 * The compare and swap instruction needs a memory alterable address that is not relative to the program counter, so the
 * address of a symbol or of a slot is made in a register first.
 */
static struct cg_operand
m68k_atomic_object(
	struct m68k_isel *isel,
	const struct ir_operand *address,
	unsigned size)
{
	struct cg_operand memory;
	cg_reg base;

	/* The address as an operand, then its register. */
	memory = m68k_address(isel, address, 0, size);
	base = m68k_memory_address(isel, &memory);

	/* Succeeded: the object at the register. */
	return cg_opd_mem(base, CG_REG_NONE, 1, 0, size);
}

/*
 * Lowers an atomic load: the plain load of every memory order.
 *
 * A load of one machine word or less is one access, and the accesses of the one processor are seen in program order.
 */
static void
m68k_lower_atomic_load(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	cg_reg scratch;
	unsigned size;

	size = m68k_atomic_size(inst);
	source = m68k_address(isel, &inst->a[0], 0, M68K_WORD);

	/* A load whose result is not used still reads the object. */
	if (inst->result == 0) {
		scratch = m68k_new_data(isel);
		m68k_emit2(isel, M68K_MOVE, m68k_memory_at(&source, 0, size), cg_opd_reg(scratch, size));
		return;
	}

	m68k_load_value(isel, inst->type, inst->result, &source);
}

/* Lowers an atomic store: the plain store of every memory order. */
static void
m68k_lower_atomic_store(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;

	m68k_atomic_size(inst);
	destination = m68k_address(isel, &inst->a[0], 0, M68K_WORD);
	m68k_store_value(isel, inst->type, &destination, &inst->a[1]);
}

/*
 * Lowers an atomic read-modify-write as a loop of compare and swap.
 *
 * The old value is read, the loop makes the new value from a copy of it and the operand, and the compare and swap stores
 * it only when the object still holds the old value; when it does not, the instruction leaves the value it found in the
 * old register and the loop goes round again.  The loop compares values, so a register saved and restored in the middle
 * of it changes nothing.  The old value is the result.
 */
static void
m68k_lower_atomic_rmw(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand object;
	struct cg_operand operand;
	cg_reg old;
	cg_reg update;
	uint32_t loop_block;
	uint32_t done_block;
	uint32_t opcode;
	unsigned size;

	size = m68k_atomic_size(inst);
	object = m68k_atomic_object(isel, &inst->a[0], size);

	/* The operand is made once, before the loop. */
	operand = m68k_register_value(isel, &inst->a[1], inst->type);
	operand.size = size;
	old = m68k_new_data(isel);
	update = m68k_new_data(isel);
	loop_block = m68k_new_block(isel);
	done_block = m68k_new_block(isel);

	/* The first value is read before the loop. */
	m68k_emit2(isel, M68K_MOVE, object, cg_opd_reg(old, size));
	m68k_emit1(isel, M68K_BRA, cg_opd_block(loop_block));

	/* The new value is the old value and the operand, or the operand alone for an exchange. */
	isel->current = loop_block;
	if (inst->rmw_op == IR_RMW_XCHG) {
		m68k_emit2(isel, M68K_MOVE, operand, cg_opd_reg(update, size));
	} else {
		switch (inst->rmw_op) {
		case IR_RMW_ADD:
			opcode = M68K_ADD;
			break;

		case IR_RMW_SUB:
			opcode = M68K_SUB;
			break;

		case IR_RMW_AND:
			opcode = M68K_AND;
			break;

		case IR_RMW_OR:
			opcode = M68K_OR;
			break;

		default:
			opcode = M68K_EOR;
			break;
		}

		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(old, size), cg_opd_reg(update, size));
		m68k_emit2(isel, opcode, operand, cg_opd_reg(update, size));
	}

	/* The swap that succeeds ends the loop; one that fails has put the value found in the old register. */
	m68k_emit3(isel, M68K_CAS, cg_opd_reg(old, size), cg_opd_reg(update, size), object);
	m68k_emit2(isel, M68K_BCC, cg_opd_imm(M68K_CC_NE, 4), cg_opd_block(loop_block));
	m68k_emit1(isel, M68K_BRA, cg_opd_block(done_block));

	/* The rest of the function goes on after the loop, with the old value as the result. */
	isel->current = done_block;
	if (inst->result != 0)
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(old, 4), cg_opd_reg(isel->vreg_map[inst->result], 4));
}

/*
 * Lowers a compare-and-exchange.
 *
 * The expected value is read from where the expected pointer points, and one compare and swap tries the exchange.  A
 * failed swap has put the value found in the expected register, which is written back where the expected value was, and the
 * result is 0; a successful one has no write back and the result is 1.
 */
static void
m68k_lower_cmpxchg(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand object;
	struct cg_operand place;
	struct cg_operand desired;
	cg_reg expected;
	cg_reg result;
	uint32_t failed_block;
	uint32_t ok_block;
	uint32_t done_block;
	unsigned size;

	size = m68k_atomic_size(inst);
	object = m68k_atomic_object(isel, &inst->a[0], size);
	place = m68k_atomic_object(isel, &inst->a[1], size);
	desired = m68k_register_value(isel, &inst->a[2], inst->type);
	desired.size = size;
	expected = m68k_new_data(isel);
	failed_block = m68k_new_block(isel);
	ok_block = m68k_new_block(isel);
	done_block = m68k_new_block(isel);

	/* One try: the flags say whether the object held the expected value. */
	m68k_emit2(isel, M68K_MOVE, place, cg_opd_reg(expected, size));
	m68k_emit3(isel, M68K_CAS, cg_opd_reg(expected, size), desired, object);
	m68k_emit2(isel, M68K_BCC, cg_opd_imm(M68K_CC_EQ, 4), cg_opd_block(ok_block));
	m68k_emit1(isel, M68K_BRA, cg_opd_block(failed_block));

	/* A failed exchange writes the value found where the expected one was. */
	result = CG_REG_NONE;
	if (inst->result != 0)
		result = isel->vreg_map[inst->result];

	isel->current = failed_block;
	m68k_emit2(isel, M68K_MOVE, cg_opd_reg(expected, size), place);
	if (result != CG_REG_NONE)
		m68k_emit2(isel, M68K_MOVEQ, cg_opd_imm(0, 4), cg_opd_reg(result, 4));

	m68k_emit1(isel, M68K_BRA, cg_opd_block(done_block));

	/* A successful one is done. */
	isel->current = ok_block;
	if (result != CG_REG_NONE)
		m68k_emit2(isel, M68K_MOVEQ, cg_opd_imm(1, 4), cg_opd_reg(result, 4));

	m68k_emit1(isel, M68K_BRA, cg_opd_block(done_block));

	/* The rest of the function goes on in the block both paths join. */
	isel->current = done_block;
}

/* Reports an operation this lowering has no form for. */
static void
m68k_lower_unsupported(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	/* Names the operation and the function, so that the report says what to rewrite. */
	zc_error(isel->diag, &inst->loc, "%s: m68k has no lowering for the operation %s", isel->out->name, ir_op_name(inst->op));
}

/*
 * Tells whether a comparison and the conditional branch after it become one
 * compare and branch: the branch tests nothing but the comparison's result,
 * and that result has no other use.
 */
static int
m68k_branch_fused(
	const struct m68k_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	/* Only a comparison fuses, and only with the branch right after it. */
	if (next == NULL)
		return 0;

	if (inst->op != IR_ICMP && inst->op != IR_FCMP)
		return 0;

	if (next->op != IR_CBR)
		return 0;

	/* The branch must read exactly the comparison's result. */
	if (inst->result == 0)
		return 0;

	if (next->a[0].kind != IR_OPD_VREG)
		return 0;

	if (next->a[0].u.vreg != inst->result)
		return 0;

	/* Nothing else may read the result, since no register holds it. */
	if (isel->use_count[inst->result] != 1)
		return 0;

	/* Succeeded: one compare and branch. */
	return 1;
}

/* Returns a new virtual register of the data class. */
static cg_reg
m68k_new_data(
	struct m68k_isel *isel)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, M68K_CLASS_DATA);

	/* Succeeded: the new register. */
	return reg;
}

/* Returns a new virtual register of the address class. */
static cg_reg
m68k_new_address(
	struct m68k_isel *isel)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, M68K_CLASS_ADDR);

	/* Succeeded: the new register. */
	return reg;
}

/* Appends an instruction to the block being lowered. */
static struct cg_inst *
m68k_append(
	struct m68k_isel *isel,
	uint32_t opcode,
	unsigned operand_count)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* Finds the machine block and adds the empty instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, opcode, operand_count, NULL);

	/* Succeeded: the instruction, whose operands the caller fills. */
	return inst;
}

/* Appends an instruction of one operand. */
static void
m68k_emit1(
	struct m68k_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operand. */
	inst = m68k_append(isel, opcode, 1);
	inst->op[0] = first;
}

/* Appends an instruction of two operands. */
static void
m68k_emit2(
	struct m68k_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = m68k_append(isel, opcode, 2);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands. */
static void
m68k_emit3(
	struct m68k_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = m68k_append(isel, opcode, 3);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends an empty machine block and returns its number. */
static uint32_t
m68k_new_block(
	struct m68k_isel *isel)
{
	struct cg_block *block;

	/* Asks the function for the block. */
	block = cg_block_new(isel->out);

	/* Succeeded: the number of the new block. */
	return block->index;
}

/* Returns the machine block of an IR block. */
static uint32_t
m68k_ir_block(
	const struct m68k_isel *isel,
	uint32_t block)
{
	/* The entry block comes first, so every IR block moves up by the base. */
	return block + isel->block_base;
}

/* Extends the low size bytes of value to a signed 64-bit value. */
static int64_t
m68k_sign_extend(
	uint64_t value,
	unsigned size)
{
	uint64_t mask;
	uint64_t sign;
	unsigned bits;

	/* A full-width value is its own signed form. */
	if (size >= 8)
		return (int64_t)value;

	/* Keeps the low bits and extends the top one of them. */
	bits = size * 8;
	mask = ((uint64_t)1 << bits) - 1;
	sign = (uint64_t)1 << (bits - 1);
	value &= mask;
	if ((value & sign) != 0)
		return -(int64_t)((mask + 1) - value);

	/* Succeeded: the value is non-negative in its width. */
	return (int64_t)value;
}

/*
 * Returns word number word (0 is the low one) of a constant of a type as a
 * signed 32-bit value: a narrow constant is extended, a 64-bit one is cut in
 * two.
 */
static int64_t
m68k_constant_word(
	uint64_t bits,
	enum ir_type type,
	unsigned word)
{
	unsigned size;

	size = ir_type_size(type);

	/* A value that fits one word is its sign extension, whichever its type. */
	if (size < 8)
		return m68k_sign_extend(bits, size);

	/* The two halves of a 64-bit value are the two words. */
	if (word == 0)
		return m68k_sign_extend(bits & 0xffffffffU, 4);

	return m68k_sign_extend((bits >> 32) & 0xffffffffU, 4);
}

/* Moves a constant into a data register: a quick move when it fits a byte, an immediate long move otherwise. */
static void
m68k_move_constant(
	struct m68k_isel *isel,
	cg_reg dst,
	int64_t value)
{
	/* A constant from -128 to 127 is part of the instruction. */
	if (value >= -128 && value <= 127) {
		m68k_emit2(isel, M68K_MOVEQ, cg_opd_imm(value, 4), cg_opd_reg(dst, 4));
		return;
	}

	m68k_emit2(isel, M68K_MOVE, cg_opd_imm(value, 4), cg_opd_reg(dst, 4));
}

/* Returns the MIR operand of an IR value that fits one word: a register or an immediate. */
static struct cg_operand
m68k_value(
	struct m68k_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	struct cg_operand value;
	cg_reg reg;

	/* Takes the value by what the operand is. */
	switch (operand->kind) {
	case IR_OPD_VREG:
		/* A register of the function. */
		reg = isel->vreg_map[operand->u.vreg];
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "value of a type that has no single register");
		value = cg_opd_reg(reg, 4);
		break;

	case IR_OPD_IMM:
		/* A constant is its low bits, as a signed value of the width. */
		value = cg_opd_imm(m68k_constant_word(operand->u.imm, type, 0), 4);
		break;

	case IR_OPD_GLOBAL:
		/* The address of a symbol is made in a register. */
		reg = m68k_new_data(isel);
		m68k_lower_global_address(isel, reg, operand->u.global.symbol, operand->u.global.offset);
		value = cg_opd_reg(reg, 4);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no value");
		value = cg_opd_none();
		break;
	}

	/* Succeeded: the value. */
	return value;
}

/* Returns an IR value of one word as a register operand, moving a constant into one. */
static struct cg_operand
m68k_register_value(
	struct m68k_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	struct cg_operand value;
	cg_reg temporary;

	/* Takes the value; a register is already what is wanted. */
	value = m68k_value(isel, operand, type);
	if (value.kind != CG_OPD_IMM)
		return value;

	/* A constant is moved into a new register. */
	temporary = m68k_new_data(isel);
	m68k_move_constant(isel, temporary, value.u.imm);

	/* Succeeded: the register that holds the constant. */
	return cg_opd_reg(temporary, 4);
}

/* Returns word number word of the storage of an IR register: its register, a half of its pair or a word of its slot. */
static struct cg_operand
m68k_result_word(
	const struct m68k_isel *isel,
	ir_vreg vreg,
	unsigned word)
{
	struct cg_pair pair;
	enum ir_type type;
	int in_pair;

	/* A register that is one word is its machine register. */
	if (isel->vreg_map[vreg] != CG_REG_NONE)
		return cg_opd_reg(isel->vreg_map[vreg], 4);

	/* A 64-bit value is its two halves, the low one first. */
	in_pair = cg_pair_is(&isel->pairs, vreg);
	if (in_pair) {
		pair = cg_pair_of(&isel->pairs, vreg);
		if (word == 0)
			return cg_opd_reg(pair.low, 4);

		return cg_opd_reg(pair.high, 4);
	}

	/* Anything else is a hardware-floating value in its slot, laid out as the memory image of the type. */
	if (isel->fp_slot[vreg] < 0)
		zc_internal_error(__FILE__, __LINE__, "register that has no storage");

	type = ir_vreg_type(isel->func, vreg);
	return cg_opd_slot((uint32_t)isel->fp_slot[vreg], m68k_word_offset(type, word), 4);
}

/* Returns word number word of an IR value as a register, an immediate or a word of memory. */
static struct cg_operand
m68k_source_word(
	struct m68k_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	unsigned word)
{
	struct cg_operand value;

	/* A register is its storage. */
	if (operand->kind == IR_OPD_VREG) {
		value = m68k_result_word(isel, operand->u.vreg, word);
		return value;
	}

	/* A constant is cut in words; a symbol's address is made in a register. */
	if (operand->kind == IR_OPD_IMM) {
		value = cg_opd_imm(m68k_constant_word(operand->u.imm, type, word), 4);
		return value;
	}

	value = m68k_value(isel, operand, type);

	/* Succeeded: the address of the symbol. */
	return value;
}

/*
 * Moves one word between a register, an immediate, a symbol's address and
 * memory.  A move of memory to memory is one instruction.
 */
static void
m68k_move_word(
	struct m68k_isel *isel,
	struct cg_operand dst,
	struct cg_operand src)
{
	/* A move of a register onto itself is nothing. */
	if (dst.kind == CG_OPD_REG && src.kind == CG_OPD_REG && dst.u.reg == src.u.reg)
		return;

	/* A constant into a register is a quick move when it fits. */
	if (dst.kind == CG_OPD_REG && src.kind == CG_OPD_IMM) {
		m68k_move_constant(isel, dst.u.reg, src.u.imm);
		return;
	}

	/* Any other pair of kinds is one move. */
	m68k_emit2(isel, M68K_MOVE, src, dst);
}

/*
 * Widens a value of a narrow integer type to 32 bits in a new register, by
 * sign or zero extension.
 */
static cg_reg
m68k_widen(
	struct m68k_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	int is_signed)
{
	struct cg_operand value;
	cg_reg wide;
	unsigned size;
	uint64_t constant;

	size = ir_type_size(type);
	wide = m68k_new_data(isel);

	/* A constant is extended here, and moved in as a 32-bit constant. */
	if (operand->kind == IR_OPD_IMM) {
		constant = operand->u.imm;
		if (is_signed) {
			m68k_move_constant(isel, wide, m68k_sign_extend(constant, size));
		} else {
			constant &= ((uint64_t)1 << (size * 8)) - 1;
			m68k_move_constant(isel, wide, m68k_sign_extend(constant, 4));
		}

		return wide;
	}

	/* A register is copied and then extended in place. */
	value = m68k_value(isel, operand, type);
	m68k_emit2(isel, M68K_MOVE, value, cg_opd_reg(wide, 4));
	if (is_signed && size == 2)
		m68k_emit1(isel, M68K_EXT, cg_opd_reg(wide, 4));
	else if (is_signed)
		m68k_emit1(isel, M68K_EXTB, cg_opd_reg(wide, 4));
	else
		m68k_emit2(isel, M68K_AND, cg_opd_imm((int64_t)(((uint64_t)1 << (size * 8)) - 1), 4), cg_opd_reg(wide, 4));

	/* Succeeded: the 32-bit register. */
	return wide;
}

/* Returns a memory operand moved by extra bytes and accessing size bytes. */
static struct cg_operand
m68k_memory_at(
	const struct cg_operand *memory,
	int64_t extra,
	unsigned size)
{
	struct cg_operand moved;

	/* Copies the operand and moves the displacement. */
	moved = *memory;
	moved.u.mem.disp += extra;
	moved.size = size;

	/* Succeeded: the moved operand. */
	return moved;
}

/* Returns an address register that holds the address of a memory operand. */
static cg_reg
m68k_memory_address(
	struct m68k_isel *isel,
	const struct cg_operand *memory)
{
	cg_reg reg;

	/* A plain register base needs no computation. */
	if (memory->u.mem.slot < 0 &&
	    memory->u.mem.symbol == 0 &&
	    memory->u.mem.index == CG_REG_NONE &&
	    memory->u.mem.disp == 0 &&
	    memory->u.mem.base != CG_REG_NONE &&
	    memory->u.mem.base >= CG_VREG_BASE)
		return memory->u.mem.base;

	/* Any other address is computed by lea. */
	reg = m68k_new_address(isel);
	m68k_emit2(isel, M68K_LEA, m68k_memory_at(memory, 0, 4), cg_opd_reg(reg, 4));

	/* Succeeded: the register that holds the address. */
	return reg;
}

/* Returns the MIR memory operand of base plus offset. */
static struct cg_operand
m68k_address(
	struct m68k_isel *isel,
	const struct ir_operand *base,
	int64_t offset,
	unsigned size)
{
	struct cg_operand result;
	const struct ir_inst *definition;
	const struct ir_symbol *symbol;
	cg_reg base_reg;
	cg_reg far_reg;
	int64_t displacement;

	base_reg = CG_REG_NONE;

	/* An offset past 32 bits wraps, as every address of this machine does. */
	displacement = m68k_sign_extend((uint64_t)offset & 0xffffffffU, 4);

	/* Finds the register or the symbol the address is made of. */
	switch (base->kind) {
	case IR_OPD_GLOBAL:
		/* A symbol's address is a constant of the link, so the access names it directly. */
		symbol = ir_symbol_at(isel->module, base->u.global.symbol);
		if (!symbol->thread_local) {
			result = cg_opd_symmem(base->u.global.symbol + 1, base->u.global.offset + displacement, CG_REF_PCREL, size);
			return result;
		}

		/* A thread-local symbol's address is made by its own sequence; the offset of the operand goes into it. */
		base_reg = m68k_lower_tls_address(isel, base->u.global.symbol, base->u.global.offset);
		break;

	case IR_OPD_VREG:
		/* The address of a slot or of a symbol that was folded names its target directly. */
		definition = isel->folded_address[base->u.vreg];
		if (definition != NULL) {
			if (definition->op == IR_SLOTADDR) {
				result = cg_opd_slot((uint32_t)isel->slot_map[definition->slot], displacement, size);
				return result;
			}

			result = cg_opd_symmem(definition->a[0].u.global.symbol + 1, definition->a[0].u.global.offset + displacement, CG_REF_PCREL, size);
			return result;
		}

		/* A pointer is moved to an address register to be a base. */
		base_reg = m68k_new_address(isel);
		m68k_emit2(isel, M68K_MOVEA, cg_opd_reg(isel->vreg_map[base->u.vreg], 4), cg_opd_reg(base_reg, 4));
		break;

	case IR_OPD_IMM:
		/* A constant address is put in an address register. */
		base_reg = m68k_new_address(isel);
		m68k_emit2(isel, M68K_MOVEA, cg_opd_imm(m68k_sign_extend(base->u.imm & 0xffffffffU, 4), 4), cg_opd_reg(base_reg, 4));
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no address");
		break;
	}

	/* A displacement beyond 16 bits is added into a register of its own. */
	if (displacement > M68K_DISPLACEMENT_LIMIT || displacement < -M68K_DISPLACEMENT_LIMIT - 1) {
		far_reg = m68k_new_address(isel);
		m68k_emit2(isel, M68K_MOVEA, cg_opd_reg(base_reg, 4), cg_opd_reg(far_reg, 4));
		m68k_emit2(isel, M68K_ADD, cg_opd_imm(displacement, 4), cg_opd_reg(far_reg, 4));
		base_reg = far_reg;
		displacement = 0;
	}

	/* Succeeded: the memory at the sum. */
	result = cg_opd_mem(base_reg, CG_REG_NONE, 1, displacement, size);
	return result;
}

/* Lowers the address of a symbol: the symbol's own address as a constant of the link. */
static void
m68k_lower_global_address(
	struct m68k_isel *isel,
	cg_reg result,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;
	cg_reg address;

	/* A thread-local symbol is reached through the thread pointer by a sequence of its own. */
	definition = ir_symbol_at(isel->module, symbol);
	if (definition->thread_local) {
		address = m68k_lower_tls_address(isel, symbol, offset);
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(address, 4), cg_opd_reg(result, 4));
		return;
	}

	/* Any other symbol's address is an immediate the linker fills. */
	m68k_emit2(isel, M68K_MOVE, cg_opd_sym(symbol + 1, offset, CG_REF_PCREL), cg_opd_reg(result, 4));
}

/*
 * Lowers the address of a thread-local symbol plus an offset into a new address register and returns it.
 *
 * The processor has no thread pointer register, so the function __m68k_read_tp (src/libc/m68k-read-tp.c) reports it in
 * a0: "jsr __m68k_read_tp; movea.l %a0, %aR; adda.l #sym@TLSLE+off, %aR".  The immediate is the offset of the symbol
 * from the thread pointer, which the linker fills with the R_68K_TLS_LE32 relocation (local-exec: this target links
 * statically only, so a symbol defined here and one defined elsewhere are reached the same way).  The call destroys the
 * caller-saved registers like any call.  The function is named by no symbol of the module: the module lists only the
 * runtime functions of the target, which i386 shares with this one, and adding a symbol would move the numbers (and so
 * the local labels) of every m68k output.  So, as the i386 general-dynamic call is, the call target is a memory
 * operand of no symbol, no register and the local-exec kind, which the emitter writes as __m68k_read_tp.  The
 * assembler's thread-local immediate is written symbol@TLSLE+offset: the modifier comes before the offset.
 *
 * Values referenced: the sequence GCC 14.4.0 makes for m68k-elf (jsr __m68k_read_tp, whose result it takes from a0, and
 * x@TLSLE for the offset); [M68KPRM] ADDA (a long immediate source).
 */
static cg_reg
m68k_lower_tls_address(
	struct m68k_isel *isel,
	uint32_t symbol,
	int64_t offset)
{
	struct cg_inst *call;
	cg_reg address;

	/* Calls the function that reports the thread pointer; the call has no arguments. */
	call = m68k_append(isel, M68K_JSR, 3);
	call->op[0] = cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 0, 4);
	call->op[0].u.mem.ref = CG_REF_TLS_LE;
	call->op[1] = cg_opd_imm(0, 4);
	call->op[2] = cg_opd_imm(0, 4);
	isel->out->has_calls = 1;

	/* Takes the thread pointer from a0 at once, and adds the symbol's offset from it. */
	address = m68k_new_address(isel);
	m68k_emit2(isel, M68K_MOVEA, cg_opd_reg(M68K_A0, 4), cg_opd_reg(address, 4));
	m68k_emit2(isel, M68K_ADD, cg_opd_sym(symbol + 1, offset, CG_REF_TLS_LE), cg_opd_reg(address, 4));

	/* Succeeded: the address register that holds the address. */
	return address;
}

/*
 * Tells whether an operand is the target of the call that reads the thread pointer: a memory operand of no symbol, no
 * register and the local-exec kind (the emitter writes the name of the function).
 */
static int
m68k_is_tls_call_target(
	const struct cg_operand *operand)
{
	if (operand->kind != CG_OPD_MEM)
		return 0;

	if (operand->u.mem.symbol != 0 || operand->u.mem.slot >= 0)
		return 0;

	if (operand->u.mem.ref != CG_REF_TLS_LE)
		return 0;

	return 1;
}

/* Returns the call target operand of a symbol: every call is to an absolute address the linker fills. */
static struct cg_operand
m68k_call_target(
	uint32_t symbol)
{
	struct cg_operand target;

	/* There is no table of jumps through which a call could go. */
	target = cg_opd_sym(symbol + 1, 0, CG_REF_CALL);

	/* Succeeded: the target. */
	return target;
}

/*
 * Copies a block of memory in pieces of 4, 2 and 1 bytes, whatever its size;
 * an align of less than 2 copies by bytes, since the pieces keep the
 * alignment of the objects.
 */
static void
m68k_copy_inline(
	struct m68k_isel *isel,
	const struct cg_operand *dst,
	const struct cg_operand *src,
	uint64_t size,
	unsigned align)
{
	uint64_t offset;
	unsigned piece;

	/* Moves the block a piece at a time from the low end, each piece in one memory-to-memory move. */
	offset = 0;
	while (offset < size) {
		piece = 1;
		if (align >= 2 && size - offset >= 4)
			piece = 4;
		else if (align >= 2 && size - offset >= 2)
			piece = 2;

		m68k_emit2(isel, M68K_MOVE, m68k_memory_at(src, (int64_t)offset, piece), m68k_memory_at(dst, (int64_t)offset, piece));
		offset += piece;
	}
}

/* Copies a block of memory inline when it is small, or by a call to memcpy when it is large. */
static void
m68k_copy_memory(
	struct m68k_isel *isel,
	const struct cg_operand *dst,
	const struct cg_operand *src,
	uint64_t size,
	unsigned align)
{
	cg_reg dst_reg;
	cg_reg src_reg;
	struct cg_operand destination_address;
	struct cg_operand source_address;
	struct cg_operand length;

	/* A small block is moved by instructions. */
	if (size <= M68K_INLINE_BLOCK_LIMIT) {
		m68k_copy_inline(isel, dst, src, size, align);
		return;
	}

	/* A large block is copied by the library. */
	dst_reg = m68k_memory_address(isel, dst);
	src_reg = m68k_memory_address(isel, src);
	destination_address = cg_opd_reg(dst_reg, 4);
	source_address = cg_opd_reg(src_reg, 4);
	length = cg_opd_imm((int64_t)size, 4);
	m68k_lower_runtime_call(isel, "memcpy", &destination_address, &source_address, &length);
}

/* Loads a value of a type from memory into the storage of an IR register. */
static void
m68k_load_value(
	struct m68k_isel *isel,
	enum ir_type type,
	ir_vreg result,
	const struct cg_operand *memory)
{
	unsigned words;
	unsigned word;
	unsigned size;

	/* A byte or a half is loaded into the low part of a register; the upper bits stay undefined to the readers anyway. */
	if (type == IR_I8 || type == IR_I16) {
		size = ir_type_size(type);
		m68k_emit2(isel, M68K_MOVE, m68k_memory_at(memory, 0, size), cg_opd_reg(isel->vreg_map[result], size));
		return;
	}

	/* Only the types that are one or two words are loaded: the extended floating types have no place here. */
	if (type != IR_I32 && type != IR_I64 && type != IR_F32 && type != IR_F64)
		zc_internal_error(__FILE__, __LINE__, "load of a type m68k has no register for");

	/* Moves each word to the register or the slot it lives in, from the place the byte order gives it. */
	words = m68k_word_count(type);
	for (word = 0;
	     word < words;
	     word++)
		m68k_move_word(isel, m68k_result_word(isel, result, word), m68k_memory_at(memory, m68k_word_offset(type, word), 4));
}

/* Stores an IR value of a type to memory. */
static void
m68k_store_value(
	struct m68k_isel *isel,
	enum ir_type type,
	const struct cg_operand *memory,
	const struct ir_operand *value)
{
	struct cg_operand source;
	unsigned words;
	unsigned word;
	unsigned size;

	/* A byte or a half is stored from the low part of its register, or as a constant of its width. */
	if (type == IR_I8 || type == IR_I16) {
		size = ir_type_size(type);
		source = m68k_value(isel, value, type);
		if (source.kind == CG_OPD_REG)
			source.size = size;
		else
			source = cg_opd_imm(m68k_sign_extend((uint64_t)source.u.imm, size), size);

		m68k_emit2(isel, M68K_MOVE, source, m68k_memory_at(memory, 0, size));
		return;
	}

	/* Only the types that are one or two words are stored. */
	if (type != IR_I32 && type != IR_I64 && type != IR_F32 && type != IR_F64)
		zc_internal_error(__FILE__, __LINE__, "store of a type m68k has no register for");

	/* Moves each word from the register, constant or slot it lives in, to the place the byte order gives it. */
	words = m68k_word_count(type);
	for (word = 0;
	     word < words;
	     word++) {
		source = m68k_source_word(isel, value, type, word);
		m68k_move_word(isel, m68k_memory_at(memory, m68k_word_offset(type, word), 4), source);
	}
}

/* Puts an operand (a register or a constant) into a register unless it is there already. */
static void
m68k_put_operand(
	struct m68k_isel *isel,
	cg_reg dst,
	struct cg_operand source)
{
	/* A constant is moved in as an immediate. */
	if (source.kind == CG_OPD_IMM) {
		m68k_move_constant(isel, dst, source.u.imm);
		return;
	}

	/* A register is moved unless it is the destination itself. */
	if (source.u.reg != dst)
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(source.u.reg, 4), cg_opd_reg(dst, 4));
}

/* Lowers a copy of a register, a constant or a symbol address. */
static void
m68k_lower_copy(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	unsigned words;
	unsigned word;

	/* The address of a symbol is made in the result. */
	if (inst->a[0].kind == IR_OPD_GLOBAL) {
		m68k_lower_global_address(isel, isel->vreg_map[inst->result], inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		return;
	}

	/* Any other value is moved a word at a time into the storage of the result. */
	words = m68k_word_count(inst->type);
	for (word = 0;
	     word < words;
	     word++)
		m68k_move_word(isel, m68k_result_word(isel, inst->result, word), m68k_source_word(isel, &inst->a[0], inst->type, word));
}

/* Lowers a constant of any type: its bits, a word at a time. */
static void
m68k_lower_constant(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	unsigned words;
	unsigned word;

	/* The extended floating types have no place on this target. */
	if (inst->type == IR_F80 || inst->type == IR_F128)
		zc_internal_error(__FILE__, __LINE__, "constant of a type m68k has no register for");

	/* Moves each word of the bits into the register, half or slot the result lives in. */
	words = m68k_word_count(inst->type);
	for (word = 0;
	     word < words;
	     word++)
		m68k_move_word(isel, m68k_result_word(isel, inst->result, word), cg_opd_imm(m68k_constant_word(inst->imm_low, inst->type, word), 4));
}

/*
 * Lowers a two-address operation: copies the first operand into the result
 * and operates on it with the second.  When the second operand is the result
 * register itself, the operation is done in a new register and moved after.
 */
static void
m68k_two_address(
	struct m68k_isel *isel,
	uint32_t opcode,
	cg_reg result,
	struct cg_operand first,
	struct cg_operand second)
{
	cg_reg target;
	int first_is_target;

	target = result;
	first_is_target = 0;
	if (first.kind == CG_OPD_REG && first.u.reg == result)
		first_is_target = 1;

	/* The copy of the first operand into the result would destroy a second operand that lives there. */
	if (second.kind == CG_OPD_REG && second.u.reg == result && !first_is_target)
		target = m68k_new_data(isel);

	/* Puts the first operand in the target unless it is there already. */
	m68k_put_operand(isel, target, first);

	/* Operates on the target with the second operand. */
	m68k_emit2(isel, opcode, second, cg_opd_reg(target, 4));

	/* Moves the answer to the result when it was made elsewhere. */
	if (target != result)
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(target, 4), cg_opd_reg(result, 4));
}

/* Lowers a two-address integer operation of up to 32 bits; the upper bits of a narrow result are undefined. */
static void
m68k_lower_binary(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first;
	struct cg_operand second;
	uint32_t opcode;

	first = m68k_value(isel, &inst->a[0], inst->type);
	second = m68k_value(isel, &inst->a[1], inst->type);

	/* Picks the instruction. */
	switch (inst->op) {
	case IR_ADD:
		opcode = M68K_ADD;
		break;

	case IR_SUB:
		opcode = M68K_SUB;
		break;

	case IR_AND:
		opcode = M68K_AND;
		break;

	case IR_OR:
		opcode = M68K_OR;
		break;

	default:
		opcode = M68K_EOR;
		break;
	}

	m68k_two_address(isel, opcode, isel->vreg_map[inst->result], first, second);
}

/* Lowers the logical operations of a 64-bit value: the same operation on each half. */
static void
m68k_lower_pair_logic(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first;
	struct cg_operand second;
	struct cg_operand destination;
	uint32_t opcode;
	unsigned word;

	/* Picks the instruction. */
	opcode = M68K_EOR;
	if (inst->op == IR_AND)
		opcode = M68K_AND;
	else if (inst->op == IR_OR)
		opcode = M68K_OR;

	/* Each half is a one-word operation of its own. */
	for (word = 0;
	     word < 2;
	     word++) {
		destination = m68k_result_word(isel, inst->result, word);
		first = m68k_source_word(isel, &inst->a[0], IR_I64, word);

		/* The complement takes one operand: it is made in the destination. */
		if (inst->op == IR_NOT) {
			m68k_put_operand(isel, destination.u.reg, first);
			m68k_emit1(isel, M68K_NOT, destination);
			continue;
		}

		second = m68k_source_word(isel, &inst->a[1], IR_I64, word);
		m68k_two_address(isel, opcode, destination.u.reg, first, second);
	}
}

/* Lowers a negation or a complement of up to 32 bits. */
static void
m68k_lower_unary(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	cg_reg result;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	source = m68k_value(isel, &inst->a[0], inst->type);

	/* Puts the operand in the result unless it is there already. */
	m68k_put_operand(isel, result, source);

	/* Negates or complements the result in place. */
	opcode = M68K_NOT;
	if (inst->op == IR_NEG)
		opcode = M68K_NEG;

	m68k_emit1(isel, opcode, cg_opd_reg(result, 4));
}

/* Lowers a multiplication of up to 32 bits: the low half of the product does not depend on the upper bits. */
static void
m68k_lower_multiply(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first;
	struct cg_operand second;

	/* A 64-bit product is a call, which the lowering of operations the target lacks has made already. */
	if (inst->type == IR_I64) {
		zc_error(isel->diag, &inst->loc, "%s: m68k multiplies 64-bit values by a call that the lowering of runtime operations makes", isel->out->name);
		return;
	}

	first = m68k_value(isel, &inst->a[0], inst->type);
	second = m68k_value(isel, &inst->a[1], inst->type);

	/* The signed multiplication gives the same low 32 bits as the unsigned one. */
	m68k_two_address(isel, M68K_MULS, isel->vreg_map[inst->result], first, second);
}

/* Lowers division and remainder: the quotient replaces the dividend and the remainder comes out in d1. */
static void
m68k_lower_division(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand dividend;
	struct cg_operand divisor;
	cg_reg result;
	cg_reg quotient;
	cg_reg wide;
	unsigned size;
	int is_signed;
	int wants_remainder;

	/* A 64-bit division is a call, which the lowering of runtime operations makes. */
	if (inst->type == IR_I64) {
		zc_error(isel->diag, &inst->loc, "%s: m68k divides 64-bit values by a call that the lowering of runtime operations makes", isel->out->name);
		return;
	}

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	is_signed = 0;
	if (inst->op == IR_SDIV || inst->op == IR_SREM)
		is_signed = 1;

	wants_remainder = 0;
	if (inst->op == IR_SREM || inst->op == IR_UREM)
		wants_remainder = 1;

	/* An 8-bit or 16-bit division is done in 32 bits, with both operands extended by the signedness of the operation. */
	if (size < 4) {
		wide = m68k_widen(isel, &inst->a[0], inst->type, is_signed);
		dividend = cg_opd_reg(wide, 4);
		wide = m68k_widen(isel, &inst->a[1], inst->type, is_signed);
		divisor = cg_opd_reg(wide, 4);
	} else {
		dividend = m68k_value(isel, &inst->a[0], inst->type);
		divisor = m68k_value(isel, &inst->a[1], inst->type);
	}

	/* A quotient alone is a two-address operation. */
	if (!wants_remainder) {
		if (is_signed)
			m68k_two_address(isel, M68K_DIVS, result, dividend, divisor);
		else
			m68k_two_address(isel, M68K_DIVU, result, dividend, divisor);

		return;
	}

	/* A remainder: the dividend is copied to a register that becomes the quotient, and d1 receives the remainder. */
	quotient = m68k_new_data(isel);
	m68k_put_operand(isel, quotient, dividend);
	if (is_signed)
		m68k_emit3(isel, M68K_DIVSL, divisor, cg_opd_reg(M68K_D1, 4), cg_opd_reg(quotient, 4));
	else
		m68k_emit3(isel, M68K_DIVUL, divisor, cg_opd_reg(M68K_D1, 4), cg_opd_reg(quotient, 4));

	m68k_emit2(isel, M68K_MOVE, cg_opd_reg(M68K_D1, 4), cg_opd_reg(result, 4));
}

/* Shifts a register by a constant count of 1 or more: an immediate of up to 8, else a count held in a register. */
static void
m68k_shift_by(
	struct m68k_isel *isel,
	uint32_t opcode,
	cg_reg target,
	unsigned count)
{
	cg_reg counter;

	/* A small count is part of the instruction. */
	if (count <= M68K_SHIFT_IMMEDIATE_LIMIT) {
		m68k_emit2(isel, opcode, cg_opd_imm((int64_t)count, 1), cg_opd_reg(target, 4));
		return;
	}

	/* A larger count is made in a register first. */
	counter = m68k_new_data(isel);
	m68k_emit2(isel, M68K_MOVEQ, cg_opd_imm((int64_t)count, 4), cg_opd_reg(counter, 4));
	m68k_emit2(isel, opcode, cg_opd_reg(counter, 4), cg_opd_reg(target, 4));
}

/* Lowers a shift with its count in a register or an immediate. */
static void
m68k_lower_shift(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand value;
	struct cg_operand count;
	cg_reg result;
	cg_reg wide;
	cg_reg counter;
	uint32_t opcode;
	unsigned amount;
	unsigned size;
	int is_signed;

	/* A 64-bit shift by a constant is two halves; by a variable it is a call the lowering of runtime operations makes. */
	if (inst->type == IR_I64) {
		if (inst->a[1].kind == IR_OPD_IMM) {
			m68k_pair_shift_imm(isel, inst);
		} else {
			zc_error(isel->diag, &inst->loc, "%s: m68k shifts 64-bit values by a variable count by a call that the lowering of runtime operations makes", isel->out->name);
		}

		return;
	}

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	opcode = M68K_LSL;
	if (inst->op == IR_LSHR)
		opcode = M68K_LSR;
	else if (inst->op == IR_ASHR)
		opcode = M68K_ASR;

	/* A right shift of a narrow value shifts its extension, since the upper bits of the register are undefined. */
	if (size < 4 && opcode != M68K_LSL) {
		is_signed = 0;
		if (opcode == M68K_ASR)
			is_signed = 1;

		wide = m68k_widen(isel, &inst->a[0], inst->type, is_signed);
		value = cg_opd_reg(wide, 4);
	} else {
		value = m68k_value(isel, &inst->a[0], inst->type);
	}

	/* A constant count is part of the instruction when it is small, and a register's worth otherwise. */
	if (inst->a[1].kind == IR_OPD_IMM) {
		amount = (unsigned)(inst->a[1].u.imm & 31U);
		m68k_put_operand(isel, result, value);
		if (amount != 0)
			m68k_shift_by(isel, opcode, result, amount);

		return;
	}

	/* A variable count is read whole by the instruction, so the upper bits of a narrow count are cleared first. */
	if (size < 4) {
		wide = m68k_widen(isel, &inst->a[1], inst->type, 0);
		count = cg_opd_reg(wide, 4);
	} else {
		count = m68k_value(isel, &inst->a[1], inst->type);
	}

	/* The count must not live in the register the first operand is copied into. */
	if (count.u.reg == result && !(value.kind == CG_OPD_REG && value.u.reg == result)) {
		counter = m68k_new_data(isel);
		m68k_emit2(isel, M68K_MOVE, count, cg_opd_reg(counter, 4));
		count = cg_opd_reg(counter, 4);
	}

	m68k_put_operand(isel, result, value);
	m68k_emit2(isel, opcode, count, cg_opd_reg(result, 4));
}

/* Lowers an integer comparison, fused with its branch when it is next. */
static void
m68k_lower_icmp(
	struct m68k_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	struct cg_operand first;
	struct cg_operand second;
	cg_reg result;
	unsigned condition;
	unsigned size;

	if ((unsigned)inst->cond >= 10U)
		zc_internal_error(__FILE__, __LINE__, "integer comparison with a floating condition");

	/* A 64-bit comparison is made on the two halves. */
	if (inst->type == IR_I64) {
		m68k_pair_compare(isel, inst, branch);
		return;
	}

	condition = m68k_icmp_condition[inst->cond];
	size = ir_type_size(inst->type);

	/* The first operand of a compare is a data register, so a constant goes to one; the compare is as wide as its operands. */
	first = m68k_register_value(isel, &inst->a[0], inst->type);
	first.size = size;
	second = m68k_value(isel, &inst->a[1], inst->type);
	if (second.kind == CG_OPD_REG)
		second.size = size;
	else
		second = cg_opd_imm(m68k_sign_extend((uint64_t)second.u.imm, size), size);

	/* A comparison with zero is the test of the register, which sets the same flags. */
	if (second.kind == CG_OPD_IMM && second.u.imm == 0)
		m68k_emit1(isel, M68K_TST, first);
	else
		m68k_emit2(isel, M68K_CMP, second, first);

	/* A fused branch jumps on the flags. */
	if (branch != NULL) {
		m68k_emit2(isel, M68K_BCC, cg_opd_imm((int64_t)condition, 4), cg_opd_block(m68k_ir_block(isel, branch->a[1].u.block)));
		m68k_emit1(isel, M68K_BRA, cg_opd_block(m68k_ir_block(isel, branch->a[2].u.block)));
		return;
	}

	/* Any other comparison sets a byte from the flags and keeps its lowest bit. */
	result = isel->vreg_map[inst->result];
	m68k_emit2(isel, M68K_SCC, cg_opd_imm((int64_t)condition, 4), cg_opd_reg(result, 1));
	m68k_emit2(isel, M68K_AND, cg_opd_imm(1, 4), cg_opd_reg(result, 4));
}

/* Lowers sign extension, zero extension and truncation between integers of up to 32 bits. */
static void
m68k_lower_int_conversion(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	cg_reg result;
	unsigned from_size;
	uint64_t value;

	/* A conversion to or from 64 bits is on register pairs. */
	if (inst->type == IR_I64 || inst->from_type == IR_I64) {
		m68k_pair_extend(isel, inst);
		return;
	}

	result = isel->vreg_map[inst->result];
	from_size = ir_type_size(inst->from_type);

	/* A constant is converted here. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		value = inst->a[0].u.imm;
		if (inst->op == IR_ZEXT)
			value &= ((uint64_t)1 << (from_size * 8)) - 1;
		else if (inst->op == IR_SEXT)
			value = (uint64_t)m68k_sign_extend(value, from_size);

		m68k_move_constant(isel, result, m68k_sign_extend(value & 0xffffffffU, 4));
		return;
	}

	source = m68k_value(isel, &inst->a[0], inst->from_type);

	/* A truncation keeps the register as it is; the readers of the narrow value ignore the upper bits. */
	if (inst->op == IR_TRUNC) {
		m68k_put_operand(isel, result, source);
		return;
	}

	/* A sign extension copies the value and extends it where it is. */
	if (inst->op == IR_SEXT) {
		m68k_put_operand(isel, result, source);
		if (from_size == 2)
			m68k_emit1(isel, M68K_EXT, cg_opd_reg(result, 4));
		else
			m68k_emit1(isel, M68K_EXTB, cg_opd_reg(result, 4));

		return;
	}

	/* A zero extension clears the bits above the source. */
	m68k_put_operand(isel, result, source);
	m68k_emit2(isel, M68K_AND, cg_opd_imm((int64_t)(((uint64_t)1 << (from_size * 8)) - 1), 4), cg_opd_reg(result, 4));
}

/* Lowers the floating-point operations: the FPU sequences, or the sign flip of software floating point. */
static void
m68k_lower_float(
	struct m68k_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	/* The negation of a software value flips a bit of an integer register. */
	if (inst->op == IR_FNEG && isel->soft_float) {
		m68k_soft_fneg(isel, inst);
		return;
	}

	/* The other operations of software floating point have been made calls before selection. */
	if (isel->soft_float) {
		zc_error(isel->diag, &inst->loc, "%s: software floating point does %s by a call that the lowering of runtime operations makes", isel->out->name, ir_op_name(inst->op));
		return;
	}

	/* The FPU does the rest: arithmetic and negation, comparison, conversion. */
	switch (inst->op) {
	case IR_FCMP:
		m68k_fp_compare(isel, inst, next);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
		m68k_fp_arith(isel, inst);
		break;

	default:
		m68k_fp_convert(isel, inst);
		break;
	}
}

/* Lowers a load of each size and type. */
static void
m68k_lower_load(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;

	/* The access is as wide as the type: the loading sets the width of each piece it reads. */
	source = m68k_address(isel, &inst->a[0], inst->offset, M68K_WORD);
	m68k_load_value(isel, inst->type, inst->result, &source);
}

/* Lowers a store of each size and type. */
static void
m68k_lower_store(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;

	/* The access is as wide as the type: the storing sets the width of each piece it writes. */
	destination = m68k_address(isel, &inst->a[0], inst->offset, M68K_WORD);
	m68k_store_value(isel, inst->type, &destination, &inst->a[1]);
}

/* Lowers a block copy inline or as a call to memcpy. */
static void
m68k_lower_memcpy(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;
	struct cg_operand source;

	/* The pieces are as wide as the alignment of the objects allows. */
	destination = m68k_address(isel, &inst->a[0], 0, M68K_WORD);
	source = m68k_address(isel, &inst->a[1], 0, M68K_WORD);
	m68k_copy_memory(isel, &destination, &source, inst->size, inst->align);
}

/* Lowers a block fill inline or as a call to memset. */
static void
m68k_lower_memset(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;
	struct cg_operand value;
	struct cg_operand destination_address;
	struct cg_operand length;
	struct cg_operand source;
	cg_reg dst_reg;
	cg_reg pattern;
	uint64_t byte_value;
	uint64_t offset;
	unsigned piece;
	int64_t word_value;

	destination = m68k_address(isel, &inst->a[0], 0, M68K_WORD);
	value = m68k_value(isel, &inst->a[1], IR_I32);

	/* A large fill is done by the library. */
	if (inst->size > M68K_INLINE_BLOCK_LIMIT) {
		dst_reg = m68k_memory_address(isel, &destination);
		destination_address = cg_opd_reg(dst_reg, 4);
		length = cg_opd_imm((int64_t)inst->size, 4);
		m68k_lower_runtime_call(isel, "memset", &destination_address, &value, &length);
		return;
	}

	/* A constant byte is repeated into the four bytes of a word at compile time. */
	pattern = CG_REG_NONE;
	word_value = 0;
	if (value.kind == CG_OPD_IMM) {
		byte_value = (uint64_t)value.u.imm & 0xffU;
		word_value = m68k_sign_extend(byte_value * 0x01010101UL, 4);
	} else {
		/* A byte in a register is repeated by multiplying it by 0x01010101. */
		pattern = m68k_new_data(isel);
		m68k_emit2(isel, M68K_MOVE, value, cg_opd_reg(pattern, 4));
		m68k_emit2(isel, M68K_AND, cg_opd_imm(255, 4), cg_opd_reg(pattern, 4));
		m68k_emit2(isel, M68K_MULS, cg_opd_imm(0x01010101, 4), cg_opd_reg(pattern, 4));
	}

	/* Writes the pattern a word, a half and a byte at a time, as the alignment allows. */
	offset = 0;
	while (offset < inst->size) {
		piece = 1;
		if (inst->align >= 2 && inst->size - offset >= 4)
			piece = 4;
		else if (inst->align >= 2 && inst->size - offset >= 2)
			piece = 2;

		if (pattern == CG_REG_NONE && piece == 4)
			source = cg_opd_imm(word_value, 4);
		else if (pattern == CG_REG_NONE && piece == 2)
			source = cg_opd_imm(m68k_sign_extend((uint64_t)word_value & 0xffffU, 2), 2);
		else if (pattern == CG_REG_NONE)
			source = cg_opd_imm(m68k_sign_extend((uint64_t)word_value & 0xffU, 1), 1);
		else
			source = cg_opd_reg(pattern, piece);

		m68k_emit2(isel, M68K_MOVE, source, m68k_memory_at(&destination, (int64_t)offset, piece));
		offset += piece;
	}
}

/* Lowers a stack allocation. */
static void
m68k_lower_alloca(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand size;
	cg_reg rounded;
	unsigned extra;

	/* A larger alignment than this is not rounded for. */
	if (inst->align > M68K_ALLOCA_ALIGN_LIMIT)
		zc_error(isel->diag, &inst->loc, "%s: an alloca aligned to more than %u bytes is not supported", isel->out->name, M68K_ALLOCA_ALIGN_LIMIT);

	/* The stack is kept a multiple of 2 bytes at least, so a block of more than that alignment has the alignment less 2 bytes more. */
	extra = 0;
	if (inst->align > M68K_SLOT_ALIGN)
		extra = inst->align - 2;

	/* Rounds the size up to a multiple of 4. */
	size = m68k_value(isel, &inst->a[0], IR_I32);
	rounded = m68k_new_data(isel);
	m68k_put_operand(isel, rounded, size);
	m68k_emit2(isel, M68K_ADD, cg_opd_imm((int64_t)extra + 3, 4), cg_opd_reg(rounded, 4));
	m68k_emit2(isel, M68K_AND, cg_opd_imm(-4, 4), cg_opd_reg(rounded, 4));

	/* Moves the stack pointer down; the block is at the bottom of what is left, above the outgoing arguments. */
	m68k_emit2(isel, M68K_SUB, cg_opd_reg(rounded, 4), cg_opd_reg(M68K_A7, 4));
	m68k_emit1(isel, M68K_ALLOCA_ADDR, cg_opd_reg(isel->vreg_map[inst->result], 4));

	/* The address of an over-aligned block is rounded up inside the extra bytes. */
	if (inst->align > M68K_SLOT_ALIGN) {
		m68k_emit2(isel, M68K_ADD, cg_opd_imm((int64_t)inst->align - 1, 4), cg_opd_reg(isel->vreg_map[inst->result], 4));
		m68k_emit2(isel, M68K_AND, cg_opd_imm(-(int64_t)inst->align, 4), cg_opd_reg(isel->vreg_map[inst->result], 4));
	}

	/* The slots stay reachable from the frame pointer while the stack pointer moves. */
	isel->out->needs_frame_pointer = 1;
}

/*
 * Calls a function of the target's runtime (memcpy, memset) with three word
 * arguments and no result.  The arguments are stored in the outgoing
 * argument area like those of any call.
 */
static void
m68k_lower_runtime_call(
	struct m68k_isel *isel,
	const char *name,
	const struct cg_operand *first,
	const struct cg_operand *second,
	const struct cg_operand *third)
{
	struct cg_inst *call;
	struct cg_operand values[3];
	struct cg_operand source;
	uint32_t symbol;
	unsigned number;

	/* The three values are the arguments, each as a whole register or a constant. */
	values[0] = *first;
	values[1] = *second;
	values[2] = *third;

	/* Three words are 12 bytes. */
	if (isel->max_call_stack < 12)
		isel->max_call_stack = 12;

	/* Stores each argument at its word of the outgoing area. */
	for (number = 0;
	     number < 3;
	     number++) {
		source = values[number];
		if (source.kind == CG_OPD_REG)
			source = cg_opd_reg(source.u.reg, 4);

		m68k_emit2(isel, M68K_MOVE, source, cg_opd_mem(M68K_A7, CG_REG_NONE, 1, 4 * (int64_t)number, 4));
	}

	/* Finds the function the module was started with and calls it. */
	symbol = ir_module_runtime_symbol(isel->module, name);
	call = m68k_append(isel, M68K_JSR, 3);
	call->op[0] = m68k_call_target(symbol);
	call->op[1] = cg_opd_imm(12, 4);
	call->op[2] = cg_opd_imm(0, 4);
	isel->out->has_calls = 1;
}

/* Stores one argument at its place in the outgoing argument area. */
static void
m68k_store_argument(
	struct m68k_isel *isel,
	const struct ir_call_arg *arg,
	const struct m68k_arg_loc *loc)
{
	struct cg_operand destination;
	struct cg_operand source;
	cg_reg widened;
	unsigned align;

	destination = cg_opd_mem(M68K_A7, CG_REG_NONE, 1, (int64_t)loc->stack_offset, 4);

	/* An aggregate is copied whole, inline whatever its size: a call of memcpy would use the very words being filled. */
	if (arg->type == IR_BLK) {
		source = m68k_address(isel, &arg->value, 0, M68K_WORD);
		destination = m68k_memory_at(&destination, (int64_t)loc->value_offset, 4);
		align = arg->agg->align;
		m68k_copy_inline(isel, &destination, &source, arg->agg->size, align);
		return;
	}

	/* A narrow integer is widened to a word by the signedness of its C type before it is stored. */
	if (arg->type == IR_I8 || arg->type == IR_I16) {
		if (arg->ext != IR_EXT_NONE) {
			widened = m68k_widen(isel, &arg->value, arg->type, arg->ext == IR_EXT_SIGN);
			source = cg_opd_reg(widened, 4);
		} else {
			source = m68k_value(isel, &arg->value, arg->type);
		}

		m68k_emit2(isel, M68K_MOVE, source, destination);
		return;
	}

	/* Any other scalar is stored a word at a time. */
	m68k_store_value(isel, arg->type, &destination, &arg->value);
}

/* Stores the result registers d0 and d1 of a call into the object an aggregate came back in. */
static void
m68k_store_result_registers(
	struct m68k_isel *isel,
	const struct cg_operand *memory,
	const struct ir_agg *agg)
{
	/* An aggregate of 8 bytes is d0 (the first four bytes) and d1. */
	if (agg->size == 8) {
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(M68K_D0, 4), m68k_memory_at(memory, 0, 4));
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(M68K_D1, 4), m68k_memory_at(memory, 4, 4));
		return;
	}

	/* A smaller one is the low bytes of d0. */
	m68k_emit2(isel, M68K_MOVE, cg_opd_reg(M68K_D0, (unsigned)agg->size), m68k_memory_at(memory, 0, (unsigned)agg->size));
}

/* Loads d0 and d1 with the object a function returns an aggregate of 1, 2, 4 or 8 bytes in. */
static void
m68k_load_result_registers(
	struct m68k_isel *isel,
	const struct cg_operand *memory,
	const struct ir_agg *agg)
{
	/* An aggregate of 8 bytes is d0 (the first four bytes) and d1. */
	if (agg->size == 8) {
		m68k_emit2(isel, M68K_MOVE, m68k_memory_at(memory, 0, 4), cg_opd_reg(M68K_D0, 4));
		m68k_emit2(isel, M68K_MOVE, m68k_memory_at(memory, 4, 4), cg_opd_reg(M68K_D1, 4));
		return;
	}

	/* A smaller one is the low bytes of d0. */
	m68k_emit2(isel, M68K_MOVE, m68k_memory_at(memory, 0, (unsigned)agg->size), cg_opd_reg(M68K_D0, (unsigned)agg->size));
}

/* Takes the result of a call from the registers it comes back in. */
static void
m68k_take_call_result(
	struct m68k_isel *isel,
	const struct ir_inst *inst,
	const struct m68k_call_layout *layout)
{
	const struct ir_call *call;
	struct cg_operand memory;
	unsigned size;
	unsigned words;
	int in_slot;

	call = inst->call;

	/* Nothing comes back from a void function. */
	if (call->ret_type == IR_VOID)
		return;

	/* An aggregate was stored where the caller wanted it, unless it came back in registers. */
	if (call->ret_type == IR_BLK) {
		if (layout->ret.by_hidden_pointer)
			return;

		memory = m68k_address(isel, &call->ret_address, 0, M68K_WORD);
		if (layout->ret.in_fp0) {
			m68k_emit2(isel, M68K_FMOVE, cg_opd_reg(M68K_FP0, 4), m68k_memory_at(&memory, 0, (unsigned)call->ret_agg->size));
			return;
		}

		m68k_store_result_registers(isel, &memory, call->ret_agg);
		return;
	}

	/* A hardware-floating value is in fp0; it is moved to its slot when anyone reads it. */
	in_slot = m68k_in_fp_slot(isel, call->ret_type);
	if (in_slot) {
		size = ir_type_size(call->ret_type);
		if (inst->result != 0 && isel->use_count[inst->result] != 0)
			m68k_emit2(isel, M68K_FMOVE, cg_opd_reg(M68K_FP0, 4), cg_opd_slot((uint32_t)isel->fp_slot[inst->result], 0, size));

		return;
	}

	/* A value nobody wants needs no copy. */
	if (inst->result == 0)
		return;

	/* The high word of a 64-bit value is in d0 and the low word in d1; a word is in d0. */
	words = m68k_word_count(call->ret_type);
	if (words == 2) {
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(M68K_D0, 4), m68k_result_word(isel, inst->result, 1));
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(M68K_D1, 4), m68k_result_word(isel, inst->result, 0));
		return;
	}

	m68k_emit2(isel, M68K_MOVE, cg_opd_reg(M68K_D0, 4), m68k_result_word(isel, inst->result, 0));
}

/* Lowers a call by the calling convention: arguments on the stack, the call and the result. */
static void
m68k_lower_call(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_call *call;
	struct m68k_call_layout layout;
	struct cg_operand target;
	struct cg_operand result_memory;
	struct cg_operand callee;
	struct cg_inst *call_inst;
	enum ir_type *types;
	const struct ir_agg **aggs;
	cg_reg callee_address;
	unsigned count;
	unsigned number;

	call = inst->call;
	count = call->arg_count;

	/* The arrays the layout reads, one entry per argument. */
	types = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(enum ir_type), sizeof(enum ir_type));
	aggs = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(const struct ir_agg *), sizeof(const struct ir_agg *));
	for (number = 0;
	     number < count;
	     number++) {
		types[number] = call->args[number].type;
		aggs[number] = call->args[number].agg;
	}

	/* Places the arguments and the result by the calling convention. */
	m68k_layout_call(count, types, (const struct ir_agg *const *)aggs, call->ret_type, call->ret_agg, isel->soft_float, isel->arena, &layout);
	if (layout.stack_bytes > isel->max_call_stack)
		isel->max_call_stack = layout.stack_bytes;

	/* The callee is a symbol, or an address register the call reads. */
	if (call->callee.kind == IR_OPD_GLOBAL) {
		target = m68k_call_target(call->callee.u.global.symbol);
	} else {
		callee = m68k_register_value(isel, &call->callee, IR_I32);
		callee_address = m68k_new_address(isel);
		m68k_emit2(isel, M68K_MOVEA, callee, cg_opd_reg(callee_address, 4));
		target = cg_opd_mem(callee_address, CG_REG_NONE, 1, 0, 4);
	}

	/* Stores the arguments. */
	for (number = 0;
	     number < count;
	     number++)
		m68k_store_argument(isel, &call->args[number], &layout.args[number]);

	/* The address of a result in memory goes in a0, as late as possible so that nothing before the call can take the register. */
	if (layout.ret.by_hidden_pointer) {
		result_memory = m68k_address(isel, &call->ret_address, 0, M68K_WORD);
		m68k_emit2(isel, M68K_LEA, result_memory, cg_opd_reg(M68K_A0, 4));
	}

	/* The call names the size of the argument area, which the frame must hold, and whether a0 carries a pointer. */
	call_inst = m68k_append(isel, M68K_JSR, 3);
	call_inst->op[0] = target;
	call_inst->op[1] = cg_opd_imm((int64_t)layout.stack_bytes, 4);
	call_inst->op[2] = cg_opd_imm(0, 4);
	if (layout.ret.by_hidden_pointer)
		call_inst->op[2] = cg_opd_imm(1, 4);

	isel->out->has_calls = 1;

	/* Takes the result from where it comes back. */
	m68k_take_call_result(isel, inst, &layout);
}

/* Lowers a return by the calling convention. */
static void
m68k_lower_return(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand value;
	struct cg_operand object;
	struct cg_operand destination;
	enum ir_type type;
	enum ir_ext ext;
	cg_reg widened;
	unsigned size;
	unsigned words;
	unsigned mask;
	int in_slot;

	type = isel->func->ret_type;
	mask = 0;

	if (type == IR_VOID) {
		/* Nothing is returned. */
		m68k_emit1(isel, M68K_RTS, cg_opd_imm(0, 4));
		return;
	}

	if (type == IR_BLK) {
		object = m68k_address(isel, &inst->a[0], 0, M68K_WORD);

		/* An aggregate that fits the floating point register comes back there. */
		if (isel->params.ret.in_fp0) {
			m68k_emit2(isel, M68K_FMOVE, m68k_memory_at(&object, 0, (unsigned)isel->func->ret_agg->size), cg_opd_reg(M68K_FP0, 4));
			m68k_emit1(isel, M68K_RTS, cg_opd_imm(0, 4));
			return;
		}

		/* An aggregate of an integer's size comes back in d0 and d1. */
		if (isel->params.ret.reg_count != 0) {
			m68k_load_result_registers(isel, &object, isel->func->ret_agg);
			mask = 1;
			if (isel->func->ret_agg->size == 8)
				mask = 3;

			m68k_emit1(isel, M68K_RTS, cg_opd_imm((int64_t)mask, 4));
			return;
		}

		/* The caller's buffer gets the bytes, and d0 carries its address back. */
		destination = cg_opd_mem(isel->hidden_return, CG_REG_NONE, 1, 0, 4);
		m68k_copy_memory(isel, &destination, &object, isel->func->ret_agg->size, isel->func->ret_agg->align);
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(isel->hidden_return, 4), cg_opd_reg(M68K_D0, 4));
		m68k_emit1(isel, M68K_RTS, cg_opd_imm(1, 4));
		return;
	}

	in_slot = m68k_in_fp_slot(isel, type);
	if (in_slot) {
		/* A hardware-floating value comes back in fp0. */
		size = ir_type_size(type);
		m68k_emit2(isel, M68K_FMOVE, cg_opd_slot((uint32_t)isel->fp_slot[inst->a[0].u.vreg], 0, size), cg_opd_reg(M68K_FP0, 4));
		m68k_emit1(isel, M68K_RTS, cg_opd_imm(0, 4));
		return;
	}

	words = m68k_word_count(type);
	if (words == 2) {
		/* A 64-bit value, and a double in software, comes back in d0 (the high word) and d1. */
		m68k_move_word(isel, cg_opd_reg(M68K_D0, 4), m68k_source_word(isel, &inst->a[0], type, 1));
		m68k_move_word(isel, cg_opd_reg(M68K_D1, 4), m68k_source_word(isel, &inst->a[0], type, 0));
		m68k_emit1(isel, M68K_RTS, cg_opd_imm(3, 4));
		return;
	}

	/* A word goes to d0; a narrow one is widened by the signedness of the C type. */
	mask = 1;
	size = ir_type_size(type);
	ext = isel->func->ret_ext;
	if (size < 4 && ext != IR_EXT_NONE) {
		widened = m68k_widen(isel, &inst->a[0], type, ext == IR_EXT_SIGN);
		m68k_emit2(isel, M68K_MOVE, cg_opd_reg(widened, 4), cg_opd_reg(M68K_D0, 4));
	} else {
		value = m68k_source_word(isel, &inst->a[0], type, 0);
		m68k_move_word(isel, cg_opd_reg(M68K_D0, 4), value);
	}

	/* The return reads the registers the result is in. */
	m68k_emit1(isel, M68K_RTS, cg_opd_imm((int64_t)mask, 4));
}

/* Lowers an unconditional or conditional branch. */
static void
m68k_lower_branch(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand condition;
	uint32_t target;
	uint64_t bits;

	/* An unreachable block ends in a jump to itself, since a block needs a terminator. */
	if (inst->op == IR_UNREACHABLE) {
		if ((inst->flags & IR_FLAG_TRAP) != 0)
			m68k_append(isel, M68K_ILLEGAL, 0);

		m68k_emit1(isel, M68K_BRA, cg_opd_block(isel->current));
		return;
	}

	/* A jump goes to the block of its target. */
	if (inst->op == IR_BR) {
		m68k_emit1(isel, M68K_BRA, cg_opd_block(m68k_ir_block(isel, inst->a[0].u.block)));
		return;
	}

	/* A branch on a constant goes one way. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		bits = inst->a[0].u.imm & 0xffffffffU;
		target = inst->a[2].u.block;
		if (bits != 0)
			target = inst->a[1].u.block;

		m68k_emit1(isel, M68K_BRA, cg_opd_block(m68k_ir_block(isel, target)));
		return;
	}

	/* A branch on a value tests it against zero and jumps to the true block when it is not. */
	condition = m68k_register_value(isel, &inst->a[0], IR_I32);
	m68k_emit1(isel, M68K_TST, condition);
	m68k_emit2(isel, M68K_BCC, cg_opd_imm(M68K_CC_NE, 4), cg_opd_block(m68k_ir_block(isel, inst->a[1].u.block)));
	m68k_emit1(isel, M68K_BRA, cg_opd_block(m68k_ir_block(isel, inst->a[2].u.block)));
}

/* Lowers a switch as a jump table or a compare chain. */
static void
m68k_lower_switch(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_switch *table;
	struct cg_operand value;
	cg_reg wide;
	uint64_t mask;
	uint64_t wanted;
	uint64_t span;
	uint32_t target;
	unsigned size;
	unsigned number;

	table = inst->switch_table;
	size = ir_type_size(inst->type);
	mask = ~(uint64_t)0;
	if (size < 8)
		mask = ((uint64_t)1 << (size * 8)) - 1;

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

		m68k_emit1(isel, M68K_BRA, cg_opd_block(m68k_ir_block(isel, target)));
		return;
	}

	/* A 64-bit value is compared half by half. */
	if (inst->type == IR_I64) {
		m68k_lower_switch_pair(isel, inst);
		return;
	}

	/* A narrow value is compared in its zero extension. */
	if (size < 4) {
		wide = m68k_widen(isel, &inst->a[0], inst->type, 0);
		value = cg_opd_reg(wide, 4);
	} else {
		value = m68k_register_value(isel, &inst->a[0], inst->type);
	}

	/* Many cases that are close together are a table indexed by the value. */
	if (table->case_count >= 4) {
		span = table->cases[table->case_count - 1].value - table->cases[0].value;
		if (span < M68K_JUMP_TABLE_LIMIT && span + 1 <= 3 * (uint64_t)table->case_count) {
			m68k_lower_switch_table(isel, inst, value.u.reg);
			return;
		}
	}

	m68k_lower_switch_chain(isel, inst, value.u.reg);
}

/*
 * Lowers a switch as a jump table: the value is made an index, a range check
 * sends the rest to the default.  The table block loads the address of the
 * table and the entry of the index (the distance from the table to the
 * block) and jumps to their sum.
 */
static void
m68k_lower_switch_table(
	struct m68k_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	cg_reg index;
	cg_reg table_address;
	cg_reg entry;
	uint32_t table_block;
	uint64_t first;
	uint64_t span;
	uint64_t wanted;
	uint64_t position;
	uint32_t target;
	unsigned table_number;
	unsigned case_number;

	table = inst->switch_table;
	first = table->cases[0].value;
	span = table->cases[table->case_count - 1].value - first;

	/* The first case becomes index 0. */
	index = m68k_new_data(isel);
	m68k_emit2(isel, M68K_MOVE, cg_opd_reg(value, 4), cg_opd_reg(index, 4));
	if (first != 0)
		m68k_emit2(isel, M68K_SUB, cg_opd_imm(m68k_sign_extend(first & 0xffffffffU, 4), 4), cg_opd_reg(index, 4));

	/* An index above the last case goes to the default; the table is in a block of its own. */
	table_block = m68k_new_block(isel);
	m68k_emit2(isel, M68K_CMP, cg_opd_imm((int64_t)span, 4), cg_opd_reg(index, 4));
	m68k_emit2(isel, M68K_BCC, cg_opd_imm(M68K_CC_HI, 4), cg_opd_block(m68k_ir_block(isel, table->default_block)));
	m68k_emit1(isel, M68K_BRA, cg_opd_block(table_block));

	/* The table block loads the table's address and the entry of the index, then jumps through the table. */
	isel->current = table_block;
	table_number = isel->jump_table_count;
	isel->jump_table_count++;
	table_address = m68k_new_address(isel);
	entry = m68k_new_data(isel);
	m68k_emit2(isel, M68K_LEA, cg_opd_imm((int64_t)table_number, 4), cg_opd_reg(table_address, 4));
	m68k_emit2(isel, M68K_MOVE, cg_opd_mem(table_address, index, 4, 0, 4), cg_opd_reg(entry, 4));
	m68k_emit2(isel, M68K_JMP_TABLE, cg_opd_mem(table_address, entry, 1, 0, 4), cg_opd_imm((int64_t)table_number, 4));

	/* The table has one entry for every value from the first to the last case. */
	case_number = 0;
	for (position = 0;
	     position <= span;
	     position++) {
		wanted = first + position;
		target = table->default_block;
		if (table->cases[case_number].value == wanted) {
			target = table->cases[case_number].block;
			if (case_number + 1 < table->case_count)
				case_number++;
		}

		m68k_emit1(isel, M68K_JT_TARGET, cg_opd_block(m68k_ir_block(isel, target)));
	}
}

/* Lowers a switch as a chain of compares, each in a block of its own, ending in a jump to the default. */
static void
m68k_lower_switch_chain(
	struct m68k_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	unsigned number;
	uint32_t next_block;

	table = inst->switch_table;

	/* Compares the value with each case value in turn. */
	for (number = 0;
	     number < table->case_count;
	     number++) {
		m68k_emit2(isel, M68K_CMP, cg_opd_imm(m68k_sign_extend(table->cases[number].value & 0xffffffffU, 4), 4), cg_opd_reg(value, 4));
		m68k_emit2(isel, M68K_BCC, cg_opd_imm(M68K_CC_EQ, 4), cg_opd_block(m68k_ir_block(isel, table->cases[number].block)));

		/* A mismatch goes on to the next compare, which sits in a new block. */
		if (number + 1 < table->case_count) {
			next_block = m68k_new_block(isel);
			m68k_emit1(isel, M68K_BRA, cg_opd_block(next_block));
			isel->current = next_block;
		}
	}

	/* No case matched. */
	m68k_emit1(isel, M68K_BRA, cg_opd_block(m68k_ir_block(isel, table->default_block)));
}

/* Lowers a switch on a 64-bit value as a chain of compares of both halves. */
static void
m68k_lower_switch_pair(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_switch *table;
	struct cg_operand low;
	struct cg_operand high;
	uint32_t next_block;
	uint32_t high_block;
	unsigned number;
	int last;

	table = inst->switch_table;
	low = m68k_source_word(isel, &inst->a[0], IR_I64, 0);
	high = m68k_source_word(isel, &inst->a[0], IR_I64, 1);

	/* Compares the two halves with each case value in turn: the low halves first, and the high halves in a block of their own. */
	for (number = 0;
	     number < table->case_count;
	     number++) {
		last = 0;
		if (number + 1 == table->case_count)
			last = 1;

		/* A mismatch goes on to the next case, or to the default after the last. */
		if (last)
			next_block = m68k_ir_block(isel, table->default_block);
		else
			next_block = m68k_new_block(isel);

		high_block = m68k_new_block(isel);
		m68k_emit2(isel, M68K_CMP, cg_opd_imm(m68k_constant_word(table->cases[number].value, IR_I64, 0), 4), low);
		m68k_emit2(isel, M68K_BCC, cg_opd_imm(M68K_CC_NE, 4), cg_opd_block(next_block));
		m68k_emit1(isel, M68K_BRA, cg_opd_block(high_block));

		isel->current = high_block;
		m68k_emit2(isel, M68K_CMP, cg_opd_imm(m68k_constant_word(table->cases[number].value, IR_I64, 1), 4), high);
		m68k_emit2(isel, M68K_BCC, cg_opd_imm(M68K_CC_EQ, 4), cg_opd_block(m68k_ir_block(isel, table->cases[number].block)));
		m68k_emit1(isel, M68K_BRA, cg_opd_block(next_block));

		if (!last)
			isel->current = next_block;
	}

	/* A switch with no case goes to the default. */
	if (table->case_count == 0)
		m68k_emit1(isel, M68K_BRA, cg_opd_block(m68k_ir_block(isel, table->default_block)));
}

/* Lowers va_start: the list is a pointer to the first argument after the named ones. */
static void
m68k_lower_vastart(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand list;
	cg_reg first_unnamed;

	/* A function that does not take "..." has no unnamed arguments to start. */
	if (!isel->func->variadic) {
		zc_error(isel->diag, &inst->loc, "%s: va_start in a function that is not variadic", isel->out->name);
		return;
	}

	/* The first unnamed argument follows the named ones in the caller's argument area. */
	list = m68k_address(isel, &inst->a[0], 0, M68K_WORD);
	first_unnamed = m68k_new_address(isel);
	m68k_emit2(isel, M68K_LEA, cg_opd_mem(M68K_A6, CG_REG_NONE, 1, (int64_t)m68k_va_start_offset(&isel->params), 4), cg_opd_reg(first_unnamed, 4));
	m68k_emit2(isel, M68K_MOVE, cg_opd_reg(first_unnamed, 4), list);
}

/* Lowers va_arg: the argument is where the list points, and the list moves past it. */
static void
m68k_lower_vaarg(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand list;
	struct cg_operand argument;
	struct cg_operand destination;
	cg_reg pointer;
	uint64_t size;
	int64_t skew;
	unsigned align;

	/* Takes the pointer to the next argument. */
	list = m68k_address(isel, &inst->a[0], 0, M68K_WORD);
	pointer = m68k_new_address(isel);
	m68k_emit2(isel, M68K_MOVEA, list, cg_opd_reg(pointer, 4));

	/* The value of a type narrower than a word sits at the end of its word, and so does an aggregate of less than 4 bytes. */
	skew = 0;
	if (inst->type == IR_I8)
		skew = 3;
	else if (inst->type == IR_I16)
		skew = 2;
	else if (inst->type == IR_BLK && inst->agg->size < 4)
		skew = (int64_t)(4 - inst->agg->size);

	/* Reads the argument where the pointer is: a scalar into the result, an aggregate into the object the instruction names. */
	argument = cg_opd_mem(pointer, CG_REG_NONE, 1, skew, 4);
	if (inst->type == IR_BLK) {
		destination = m68k_address(isel, &inst->a[1], 0, M68K_WORD);
		align = inst->agg->align;
		m68k_copy_memory(isel, &destination, &argument, inst->agg->size, align);
	} else {
		m68k_load_value(isel, inst->type, inst->result, &argument);
	}

	/* Moves the list past the argument, a multiple of 4 bytes. */
	size = m68k_va_arg_size(inst->type, inst->agg);
	m68k_emit2(isel, M68K_ADD, cg_opd_imm((int64_t)size, 4), cg_opd_reg(pointer, 4));
	m68k_emit2(isel, M68K_MOVE, cg_opd_reg(pointer, 4), list);
}
