/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The end of the PowerPC code generators: the assembly text of a function
 * body, shared by the 32-bit and the 64-bit targets.  Each line is a tab,
 * the mnemonic (the extended mnemonics for conditional branches), a tab and
 * the operands separated by commas, with registers as %r3, %f1 and %cr0.  A
 * conditional branch whose target is out of the reach of its 14-bit field is
 * written as the inverted branch over an unconditional one.
 *
 * Every 64-bit function begins with its global entry, which sets the TOC
 * pointer r2 from the entry address in r12, and the local entry after it
 * (the symbol's other field records the distance between the two); the
 * machine function has no instruction for them because they are the same
 * text everywhere.
 *
 * The instructions that expand into several: a value made from a condition
 * register bit (SETCC), the indirect branch through a table of block
 * offsets (JMP_TABLE), and the address of a dynamic allocation
 * (ALLOCA_ADDR, which the frame layout gave its offset from r1), and the two
 * reservation loops of the atomics (a load-and-reserve, the new value, a
 * store-conditional and the branch back, between the numeric labels 1 and 2).
 * The words of every instruction are counted before anything is written so that
 * the far branches are known.
 */

#include <stdint.h>
#include <stdlib.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/*
 * The reach of a conditional branch, in words from the branch itself: its
 * 14-bit field holds a signed number of words.
 *
 * Values referenced: [PEM32] 8 "bc" (BD is a 14-bit field, the target is the
 * branch address plus BD followed by two zero bits).
 */
#define PPC_BRANCH_REACH_BACK		8192
#define PPC_BRANCH_REACH_FORWARD	8191

/*
 * The words of the sequence a JMP_TABLE expands to: one more on the 64-bit
 * CPU, whose entries are sign extended.
 */
#define PPC_TABLE_JUMP_WORDS_32		10U
#define PPC_TABLE_JUMP_WORDS_64		11U

/*
 * The words of the reservation loops: an exchange is reserve, store-conditional and branch; the other
 * read-modify-write operations compute the new value between the two; the compare-and-exchange is reserve,
 * compare, branch out, store-conditional and branch back.
 */
#define PPC_RMW_EXCHANGE_WORDS		3U
#define PPC_RMW_LOOP_WORDS		4U
#define PPC_CMPXCHG_LOOP_WORDS		5U

/*
 * The words of the loops of a byte and a halfword, which work on the word that holds the object: the part that
 * finds the word, the place of the object in it and its mask (one word more for a halfword, whose mask needs two
 * words), the part before the loop that shifts the operand into place, the loop, and the part that takes the old
 * value out of the word.
 */
#define PPC_SUBWORD_PROLOGUE_WORDS	6U
#define PPC_SUBWORD_EXTRACT_WORDS	2U

/*
 * The words of the sequence that makes the address of a place that moves with the load address (the global offset
 * table's start, or a symbol bound at link time): the call to the next word, the read of the link register and the two
 * additions of the distance.
 */
#define PPC_PLACE_ADDRESS_WORDS		4U

/*
 * The registers of the PowerPC by their names in the assembly text, without
 * the percent sign.
 */
static const char *const ppc_gpr_names[32] = {
	"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
	"r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
	"r16", "r17", "r18", "r19", "r20", "r21", "r22", "r23",
	"r24", "r25", "r26", "r27", "r28", "r29", "r30", "r31"
};

static const char *const ppc_fpr_names[32] = {
	"f0", "f1", "f2", "f3", "f4", "f5", "f6", "f7",
	"f8", "f9", "f10", "f11", "f12", "f13", "f14", "f15",
	"f16", "f17", "f18", "f19", "f20", "f21", "f22", "f23",
	"f24", "f25", "f26", "f27", "f28", "f29", "f30", "f31"
};

static const char *const ppc_cr_names[8] = {
	"cr0", "cr1", "cr2", "cr3", "cr4", "cr5", "cr6", "cr7"
};

/*
 * The branch mnemonics of a condition (enum ppc_cond), and the condition
 * that tests the opposite.
 */
static const char *const ppc_branch_names[8] = {
	"blt", "bge", "bgt", "ble", "beq", "bne", "bun", "bnu"
};

static const unsigned char ppc_opposite_condition[8] = {
	PPC_CC_GE, PPC_CC_LT, PPC_CC_LE, PPC_CC_GT, PPC_CC_NE, PPC_CC_EQ, PPC_CC_NU, PPC_CC_UN
};

/*
 * For each condition, which bit of its CR field it reads (0 less, 1 greater,
 * 2 equal, 3 unordered), and whether the value is the opposite of the bit.
 */
static const unsigned char ppc_condition_bit[8] = {
	0, 0, 1, 1, 2, 2, 3, 3
};

static const unsigned char ppc_condition_inverted[8] = {
	0, 1, 0, 1, 0, 1, 0, 1
};

/*
 * The state of writing one function: where every block starts, in words,
 * and which conditional branches are written in the far form.  It lives for
 * one call of ppc_emit_body.
 */
struct ppc_emit_state {
	const struct cg_func *func;
	const struct ir_module *module;
	uint32_t symbol;		/* the function's own symbol, which numbers its labels */
	int is_64;			/* the 64-bit CPU: the function has a global entry */
	uint32_t block_count;
	uint32_t *block_start;		/* the word of the function where each block's label is */
	uint32_t *first_inst;		/* the number of the first instruction of each block among all of them */
	unsigned char *far_branch;	/* for each instruction, 1 when it is a conditional branch written as a far one */
};

static void ppc_emit_begin(struct ppc_emit_state *state, const struct cg_func *func, const struct ir_module *module);
static void ppc_emit_end(struct ppc_emit_state *state);
static unsigned ppc_inst_words(const struct ppc_emit_state *state, uint32_t block_number, const struct cg_inst *inst, int far_branch);
static void ppc_layout(struct ppc_emit_state *state);
static void ppc_emit_entry(const struct ppc_emit_state *state, struct zc_buf *out);
static void ppc_emit_label(const struct ppc_emit_state *state, uint32_t block, struct zc_buf *out);
static void ppc_emit_inst(const struct ppc_emit_state *state, uint32_t block_number, const struct cg_inst *inst, int far_branch, struct zc_buf *out);
static void ppc_emit_register(struct zc_buf *out, cg_reg reg);
static void ppc_emit_operand(const struct ppc_emit_state *state, const struct cg_operand *operand, int part, struct zc_buf *out);
static void ppc_emit_operands(const struct ppc_emit_state *state, const struct cg_inst *inst, unsigned first, unsigned count, int part, struct zc_buf *out);
static void ppc_emit_memory(const struct ppc_emit_state *state, const struct cg_mem *mem, struct zc_buf *out);
static void ppc_emit_place_address(const struct ppc_emit_state *state, const struct cg_inst *inst, uint32_t number, struct zc_buf *out);
static void ppc_emit_symbol(const struct ppc_emit_state *state, const struct cg_operand *operand, int part, struct zc_buf *out);
static void ppc_emit_mnemonic(struct zc_buf *out, const char *mnemonic);
static const char *ppc_plain_mnemonic(const struct cg_inst *inst);
static const char *ppc_access_mnemonic(const struct cg_inst *inst, unsigned size);
static void ppc_emit_access(const struct ppc_emit_state *state, const struct cg_inst *inst, struct zc_buf *out);
static void ppc_emit_branch(const struct ppc_emit_state *state, const struct cg_inst *inst, int far_branch, struct zc_buf *out);
static void ppc_emit_setcc(const struct cg_inst *inst, struct zc_buf *out);
static void ppc_emit_table_jump(const struct ppc_emit_state *state, const struct cg_block *block, uint32_t inst_number, struct zc_buf *out);
static void ppc_emit_atomic_loop(const struct ppc_emit_state *state, const struct cg_inst *inst, struct zc_buf *out);
static unsigned ppc_subword_loop_words(const struct cg_inst *inst);
static void ppc_emit_subword_prologue(unsigned size, struct zc_buf *out);
static void ppc_emit_subword_rmw(enum ir_rmw_op operation, unsigned size, struct zc_buf *out);
static void ppc_emit_subword_cmpxchg(unsigned size, struct zc_buf *out);
static void ppc_emit_line(struct zc_buf *out, const char *text);

/*
 * Writes one function's body as assembly text: the entry of a 64-bit
 * function, then each block's label and instructions.
 *
 * A jump to the block that follows is left out.  The words of a jump table
 * follow the instruction that reads it, and the table's entries are not
 * instructions of their own.
 */
void
ppc_emit_body(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	struct ppc_emit_state state;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	int far_branch;

	/* Counts the words of every instruction and finds the conditional branches that are out of reach. */
	ppc_emit_begin(&state, func, module);
	ppc_layout(&state);

	/* The two entries of a 64-bit function come before the first block. */
	if (state.is_64)
		ppc_emit_entry(&state, out);

	/* Writes each block in order. */
	for (block_number = 0;
	     block_number < state.block_count;
	     block_number++) {
		block = cg_block_at(func, block_number);

		/* Every block has a label, the first one included. */
		ppc_emit_label(&state, block_number, out);
		zc_buf_puts(out, ":\n");

		/* Writes the instructions of the block. */
		inst_count = cg_inst_count(block);
		inst_number = 0;
		while (inst_number < inst_count) {
			inst = cg_inst_at(block, inst_number);

			/* A table jump writes its table too, and takes the entries that follow it with it. */
			if (inst->opcode == PPC_JMP_TABLE) {
				ppc_emit_table_jump(&state, block, inst_number, out);
				inst_number++;
				while (inst_number < inst_count && cg_inst_at(block, inst_number)->opcode == PPC_JT_TARGET)
					inst_number++;

				continue;
			}

			/* The address of a place that moves with the load address is written with a label of its own. */
			if (inst->opcode == PPC_GOT_BASE || inst->opcode == PPC_PCREL_ADDR) {
				ppc_emit_place_address(&state, inst, state.first_inst[block_number] + inst_number, out);
				inst_number++;
				continue;
			}

			/* Writes the instruction; a conditional branch may be in the far form. */
			far_branch = state.far_branch[state.first_inst[block_number] + inst_number];
			ppc_emit_inst(&state, block_number, inst, far_branch, out);
			inst_number++;
		}
	}

	/* Releases what the writing needed. */
	ppc_emit_end(&state);
}

/*
 * Returns the name of a register without the percent sign.
 *
 * The size is not used: a register has one name whatever it is accessed with.
 */
const char *
ppc_register_name(
	cg_reg reg,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(size);

	/* A general register by its number. */
	if (reg >= PPC_R1 && reg <= PPC_R31)
		return ppc_gpr_names[reg];

	/* A floating-point register by its number. */
	if (reg >= PPC_F0 && reg <= PPC_F31)
		return ppc_fpr_names[reg - PPC_F0];

	/* The condition register fields. */
	if (reg >= PPC_CR0 && reg <= PPC_CR7)
		return ppc_cr_names[reg - PPC_CR0];

	/* The registers that are not numbered with the others. */
	if (reg == PPC_R0)
		return "r0";

	if (reg == PPC_LR)
		return "lr";

	if (reg == PPC_CTR)
		return "ctr";

	if (reg == PPC_XER)
		return "xer";

	/* No other register has a name. */
	zc_internal_error(__FILE__, __LINE__, "register name for an unknown register");
	return NULL;
}

/* Starts the state of writing a function: its symbol, its CPU and the tables the layout fills. */
static void
ppc_emit_begin(
	struct ppc_emit_state *state,
	const struct cg_func *func,
	const struct ir_module *module)
{
	const struct cg_block *block;
	uint32_t block_number;
	uint32_t inst_total;

	/* The function's own symbol numbers its labels. */
	state->func = func;
	state->module = module;
	state->symbol = ir_symbol_find(module, func->name);
	if (state->symbol == IR_NONE)
		zc_internal_error(__FILE__, __LINE__, "function without a symbol");

	/* The 64-bit CPU is the one whose functions have a global entry. */
	state->is_64 = 0;
	if (module->target->arch == ZC_ARCH_PPC64)
		state->is_64 = 1;

	/* Numbers the instructions of the whole function, a block after the other. */
	state->block_count = cg_block_count(func);
	state->block_start = zc_xcalloc((size_t)state->block_count + 1, sizeof(uint32_t));
	state->first_inst = zc_xcalloc((size_t)state->block_count + 1, sizeof(uint32_t));
	inst_total = 0;
	for (block_number = 0;
	     block_number < state->block_count;
	     block_number++) {
		block = cg_block_at(func, block_number);
		state->first_inst[block_number] = inst_total;
		inst_total += cg_inst_count(block);
	}

	/* No conditional branch is far until the layout finds one out of reach. */
	state->far_branch = zc_xcalloc((size_t)inst_total + 1, 1);
}

/* Releases the tables of a function's state. */
static void
ppc_emit_end(
	struct ppc_emit_state *state)
{
	/* The three tables were allocated by ppc_emit_begin. */
	free(state->block_start);
	free(state->first_inst);
	free(state->far_branch);
}

/*
 * Returns the number of words an instruction is written as.
 *
 * Every instruction is one word except the ones that expand, a jump to the
 * next block (which is left out), a far conditional branch and the
 * entries of a jump table (one word of data each).
 */
static unsigned
ppc_inst_words(
	const struct ppc_emit_state *state,
	uint32_t block_number,
	const struct cg_inst *inst,
	int far_branch)
{
	unsigned condition;
	unsigned subword_words;

	/* A jump to the next block falls through. */
	if (inst->opcode == PPC_B && inst->op[0].u.block == block_number + 1)
		return 0;

	/* A far conditional branch is the opposite branch over a jump. */
	if (inst->opcode == PPC_BC && far_branch)
		return 2;

	/* A value made from a condition: the register, the bit, and the inversion when the condition is a negative one. */
	if (inst->opcode == PPC_SETCC) {
		condition = (unsigned)inst->op[2].u.imm;
		if (ppc_condition_inverted[condition & 7U])
			return 3;

		return 2;
	}

	/* A reservation loop of a byte or a halfword works in a word, which takes more words. */
	if (inst->opcode == PPC_ATOMIC_RMW_LOOP || inst->opcode == PPC_CMPXCHG_LOOP) {
		subword_words = ppc_subword_loop_words(inst);
		if (subword_words != 0)
			return subword_words;
	}

	/* A reservation loop is a few words, by the operation and not by the width. */
	if (inst->opcode == PPC_ATOMIC_RMW_LOOP) {
		if ((unsigned)(inst->op[0].u.imm & 255) == (unsigned)IR_RMW_XCHG)
			return PPC_RMW_EXCHANGE_WORDS;

		return PPC_RMW_LOOP_WORDS;
	}

	if (inst->opcode == PPC_CMPXCHG_LOOP)
		return PPC_CMPXCHG_LOOP_WORDS;

	/* The address of a place that moves with the load address is a call to the next instruction and three more. */
	if (inst->opcode == PPC_GOT_BASE || inst->opcode == PPC_PCREL_ADDR)
		return PPC_PLACE_ADDRESS_WORDS;

	/* A table jump is several words before its table. */
	if (inst->opcode == PPC_JMP_TABLE) {
		if (state->is_64)
			return PPC_TABLE_JUMP_WORDS_64;

		return PPC_TABLE_JUMP_WORDS_32;
	}

	/* Succeeded: any other instruction is one word. */
	return 1;
}

/*
 * Finds where every block starts and which conditional branches cannot
 * reach their target.
 *
 * A far branch is two words, so it moves the blocks after it and may put
 * another branch out of reach; the passes repeat until no branch changes
 * (a branch only ever becomes far, so they end).
 */
static void
ppc_layout(
	struct ppc_emit_state *state)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t inst_count;
	uint32_t position;
	uint32_t target;
	uint32_t index;
	int64_t distance;
	int changed;

	/* Repeats until the far branches are the same in two passes. */
	changed = 1;
	while (changed) {
		changed = 0;

		/* Places each block after the words of the ones before it. */
		position = 0;
		for (block_number = 0;
		     block_number < state->block_count;
		     block_number++) {
			state->block_start[block_number] = position;
			block = cg_block_at(state->func, block_number);
			inst_count = cg_inst_count(block);
			for (inst_number = 0;
			     inst_number < inst_count;
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				index = state->first_inst[block_number] + inst_number;
				position += ppc_inst_words(state, block_number, inst, state->far_branch[index]);
			}
		}

		/* Finds the conditional branches whose target is more than the reach of the field away. */
		for (block_number = 0;
		     block_number < state->block_count;
		     block_number++) {
			block = cg_block_at(state->func, block_number);
			inst_count = cg_inst_count(block);
			position = state->block_start[block_number];
			for (inst_number = 0;
			     inst_number < inst_count;
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				index = state->first_inst[block_number] + inst_number;
				if (inst->opcode == PPC_BC && !state->far_branch[index]) {
					target = state->block_start[inst->op[2].u.block];
					distance = (int64_t)target - (int64_t)position;
					if (distance < -PPC_BRANCH_REACH_BACK || distance > PPC_BRANCH_REACH_FORWARD) {
						state->far_branch[index] = 1;
						changed = 1;
					}
				}

				position += ppc_inst_words(state, block_number, inst, state->far_branch[index]);
			}
		}
	}
}

/*
 * Writes the global entry and the local entry marker of a 64-bit function.
 *
 * The global entry computes r2 from the address of the function, which the
 * caller put in r12; the local entry is the word after it, for a caller that
 * already has the right r2.
 *
 * Values referenced: [ELFV2] 2.3.2.1 "Function Entry Points" and 3.4.1 (the two
 * instructions that set r2 from r12, and the local entry offset recorded in
 * the symbol).
 */
static void
ppc_emit_entry(
	const struct ppc_emit_state *state,
	struct zc_buf *out)
{
	const struct ir_symbol *entry;

	/* Names the function. */
	entry = ir_symbol_at(state->module, state->symbol);

	/* The two words that set the TOC pointer from the entry address. */
	zc_buf_printf(out, "\taddis\t%%r2, %%r12, (.TOC.-%s)@ha\n", entry->name);
	zc_buf_printf(out, "\taddi\t%%r2, %%r2, (.TOC.-%s)@l\n", entry->name);

	/* Records the distance from the global entry to the local entry in the symbol. */
	zc_buf_printf(out, "\t.localentry\t%s, .-%s\n", entry->name, entry->name);
}

/* Writes the name of a block's label. */
static void
ppc_emit_label(
	const struct ppc_emit_state *state,
	uint32_t block,
	struct zc_buf *out)
{
	/* The label is the shared form, so that every target names blocks alike. */
	cg_emit_block_label(state->module, state->symbol, block, out);
}

/* Writes a line of text and its newline. */
static void
ppc_emit_line(
	struct zc_buf *out,
	const char *text)
{
	/* The tab that separates the mnemonic column from the label column. */
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, text);
	zc_buf_putc(out, '\n');
}

/* Writes the start of an instruction line: a tab and the mnemonic. */
static void
ppc_emit_mnemonic(
	struct zc_buf *out,
	const char *mnemonic)
{
	/* The operands, when there are any, follow after a tab of their own. */
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, mnemonic);
}

/* Writes a register with its percent sign. */
static void
ppc_emit_register(
	struct zc_buf *out,
	cg_reg reg)
{
	const char *name;

	/* Names the register. */
	name = ppc_register_name(reg, 8);
	zc_buf_putc(out, '%');
	zc_buf_puts(out, name);
}

/*
 * Writes a memory operand: the displacement and the base register.
 *
 * A slot must have been given its place before the text is written.  A symbol is only written for the slot of the
 * global offset table, which the 32-bit CPU names name@got(base) and the 64-bit CPU name@got@l(base).
 */
static void
ppc_emit_memory(
	const struct ppc_emit_state *state,
	const struct cg_mem *mem,
	struct zc_buf *out)
{
	int64_t addend;

	/* A slot of the frame must have been given its place. */
	if (mem->slot >= 0)
		zc_internal_error(__FILE__, __LINE__, "memory operand that is not resolved");

	/* A displacement form has no index register. */
	if (mem->index != CG_REG_NONE)
		zc_internal_error(__FILE__, __LINE__, "indexed memory operand in a displacement form");

	/* The offset of a thread-local symbol is read through its word of the table: the 64-bit CPU names the low half of the address, name@got@tprel@l(base), and the 32-bit CPU the offset from the table's pointer, name@got@tprel(base). */
	if (mem->symbol != 0 && mem->ref == CG_REF_TLS_IE && mem->base != CG_REG_NONE) {
		cg_emit_symbol_name(state->module, mem->symbol, out);
		if (state->is_64)
			zc_buf_puts(out, "@got@tprel@l(");
		else
			zc_buf_puts(out, "@got@tprel(");

		ppc_emit_register(out, mem->base);
		zc_buf_putc(out, ')');
		return;
	}

	/* The slot of a symbol in the global offset table: the 64-bit CPU names the low half of the slot's offset from the TOC pointer, name@got@l(base), whose displacement is the symbol's own (the slot holds the symbol, so there is no addend). */
	if (mem->symbol != 0 && mem->ref == CG_REF_GOT && state->is_64 && mem->base != CG_REG_NONE) {
		if (mem->disp != 0)
			zc_internal_error(__FILE__, __LINE__, "slot of the global offset table with a displacement");

		cg_emit_symbol_name(state->module, mem->symbol, out);
		zc_buf_puts(out, "@got@l(");
		ppc_emit_register(out, mem->base);
		zc_buf_putc(out, ')');
		return;
	}

	/* The slot of a symbol in the global offset table is named from the table's pointer: name@got(base). */
	if (mem->symbol != 0) {
		if (mem->ref != CG_REF_GOT || state->is_64 || mem->base == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "memory operand that is not resolved");

		cg_emit_symbol_name(state->module, mem->symbol, out);
		addend = mem->disp;
		if (addend > 0)
			zc_buf_printf(out, "+%ld", (long)addend);
		else if (addend < 0)
			zc_buf_printf(out, "%ld", (long)addend);

		zc_buf_puts(out, "@got(");
		ppc_emit_register(out, mem->base);
		zc_buf_putc(out, ')');
		return;
	}

	zc_buf_printf(out, "%ld(", (long)mem->disp);
	ppc_emit_register(out, mem->base);
	zc_buf_putc(out, ')');
}

/*
 * Writes a symbol with its addend and, for the halves of an address, the
 * modifier of how it is reached.
 *
 * part is 0 for the whole symbol, 1 for the high half and 2 for the low half.
 * On the 64-bit CPU a symbol is reached relative to the TOC pointer (the
 * reference kind of the operand names it so), through the GOT when the kind is
 * the GOT; on the 32-bit CPU the halves are absolute.
 *
 * Values referenced: [ELFV2] 3.5.5 "Assembler Syntax" (the @toc@ha, @toc@l, @got@ha and @got@l
 * modifiers) and [PPCABI] 4 (@ha, @l).
 */
static void
ppc_emit_symbol(
	const struct ppc_emit_state *state,
	const struct cg_operand *operand,
	int part,
	struct zc_buf *out)
{
	const char *modifier;
	int64_t addend;

	/* The name, and the addend with its sign. */
	cg_emit_symbol_name(state->module, operand->u.sym.symbol, out);
	addend = operand->u.sym.addend;
	if (addend > 0)
		zc_buf_printf(out, "+%ld", (long)addend);
	else if (addend < 0)
		zc_buf_printf(out, "%ld", (long)addend);

	/* A whole symbol has no modifier, except the one an initial-exec add names to stand for the thread pointer. */
	if (part == 0) {
		if (operand->u.sym.ref == CG_REF_TLS_IE)
			zc_buf_puts(out, "@tls");

		return;
	}

	/* Chooses the modifier by how the symbol is reached. */
	modifier = NULL;
	if (operand->u.sym.ref == CG_REF_PCREL) {
		if (state->is_64)
			modifier = "@toc@ha";
		else
			modifier = "@ha";

		if (part == 2) {
			if (state->is_64)
				modifier = "@toc@l";
			else
				modifier = "@l";
		}
	} else if (operand->u.sym.ref == CG_REF_GOT) {
		modifier = "@got@ha";
		if (part == 2)
			modifier = "@got@l";
	} else if (operand->u.sym.ref == CG_REF_TLS_LE) {
		/* The halves of the offset from the thread pointer. */
		modifier = "@tprel@ha";
		if (part == 2)
			modifier = "@tprel@l";
	} else if (operand->u.sym.ref == CG_REF_TLS_IE) {
		/* The high half of the address of the symbol's word of the table; the low half is in the load that reads it. */
		modifier = "@got@tprel@ha";
	} else if (operand->u.sym.ref == CG_REF_TLS_GD) {
		/* The halves of the address of the symbol's pair of words of the table; the 32-bit CPU's table is small, so one addi names it whole. */
		modifier = "@got@tlsgd@ha";
		if (part == 2)
			modifier = "@got@tlsgd@l";

		if (!state->is_64)
			modifier = "@got@tlsgd";
	}

	/* A call target is not an address half. */
	if (modifier == NULL)
		zc_internal_error(__FILE__, __LINE__, "symbol half with a reference kind that has no text yet");

	zc_buf_puts(out, modifier);
}

/*
 * Writes one operand: a register, an immediate, a memory operand, a symbol
 * or a block label.
 *
 * part is as for ppc_emit_symbol.
 */
static void
ppc_emit_operand(
	const struct ppc_emit_state *state,
	const struct cg_operand *operand,
	int part,
	struct zc_buf *out)
{
	/* Writes the operand by its kind. */
	switch (operand->kind) {
	case CG_OPD_REG:
		ppc_emit_register(out, operand->u.reg);
		break;

	case CG_OPD_IMM:
		zc_buf_printf(out, "%ld", (long)operand->u.imm);
		break;

	case CG_OPD_MEM:
		ppc_emit_memory(state, &operand->u.mem, out);
		break;

	case CG_OPD_SYM:
		ppc_emit_symbol(state, operand, part, out);
		break;

	case CG_OPD_BLOCK:
		ppc_emit_label(state, operand->u.block, out);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that has no text");
		break;
	}
}

/*
 * Writes operands first to first + count - 1 of an instruction, after a tab,
 * separated by commas.
 */
static void
ppc_emit_operands(
	const struct ppc_emit_state *state,
	const struct cg_inst *inst,
	unsigned first,
	unsigned count,
	int part,
	struct zc_buf *out)
{
	unsigned position;

	/* The instruction must have the operands asked for. */
	if (first + count > inst->operand_count)
		zc_internal_error(__FILE__, __LINE__, "instruction with too few operands");

	/* Writes them in order. */
	for (position = first;
	     position < first + count;
	     position++) {
		if (position == first)
			zc_buf_putc(out, '\t');
		else
			zc_buf_puts(out, ", ");

		ppc_emit_operand(state, &inst->op[position], part, out);
	}
}

/*
 * Returns the mnemonic of an instruction whose text is its mnemonic and its
 * operands in the order they are stored, or NULL when it needs more care.
 *
 * Where the word and the doubleword form differ the size of the first
 * operand chooses; the operations that read a doubleword whatever their
 * size (add, and, or, mr and the like) have one name.
 */
static const char *
ppc_plain_mnemonic(
	const struct cg_inst *inst)
{
	int doubleword;
	int single;

	/* The size of the first operand chooses between the word and the doubleword form, and between a single and a double. */
	doubleword = 0;
	single = 0;
	if (inst->operand_count > 0 && inst->op[0].kind == CG_OPD_REG) {
		if (inst->op[0].size == 8)
			doubleword = 1;

		if (inst->op[0].size == 4)
			single = 1;
	}

	/* Names the instruction by its opcode. */
	switch (inst->opcode) {
	case PPC_LI:
		return "li";
	case PPC_LIS:
		return "lis";
	case PPC_ADDI:
		return "addi";
	case PPC_ADDIS:
		return "addis";
	case PPC_ADD:
		return "add";
	case PPC_ADDC:
		return "addc";
	case PPC_ADDE:
		return "adde";
	case PPC_ADDZE:
		return "addze";
	case PPC_SUBF:
		return "subf";
	case PPC_SUBFC:
		return "subfc";
	case PPC_SUBFE:
		return "subfe";
	case PPC_SUBFZE:
		return "subfze";
	case PPC_SUBFIC:
		return "subfic";
	case PPC_NEG:
		return "neg";
	case PPC_MULL:
		if (doubleword)
			return "mulld";

		return "mullw";
	case PPC_MULLI:
		return "mulli";
	case PPC_MULHWU:
		return "mulhwu";
	case PPC_DIVS:
		if (doubleword)
			return "divd";

		return "divw";
	case PPC_DIVU:
		if (doubleword)
			return "divdu";

		return "divwu";
	case PPC_AND:
		return "and";
	case PPC_ANDC:
		return "andc";
	case PPC_OR:
		return "or";
	case PPC_XOR:
		return "xor";
	case PPC_NOR:
		return "nor";
	case PPC_ANDI_DOT:
		return "andi.";
	case PPC_ORI:
		return "ori";
	case PPC_ORIS:
		return "oris";
	case PPC_XORI:
		return "xori";
	case PPC_XORIS:
		return "xoris";
	case PPC_SL:
		if (doubleword)
			return "sld";

		return "slw";
	case PPC_SR:
		if (doubleword)
			return "srd";

		return "srw";
	case PPC_SRA:
		if (doubleword)
			return "srad";

		return "sraw";
	case PPC_SRAI:
		if (doubleword)
			return "sradi";

		return "srawi";
	case PPC_RLDICL:
		return "rldicl";
	case PPC_RLDICR:
		return "rldicr";
	case PPC_EXTSB:
		return "extsb";
	case PPC_EXTSH:
		return "extsh";
	case PPC_EXTSW:
		return "extsw";
	case PPC_MR:
		return "mr";
	case PPC_CMP:
		if (doubleword)
			return "cmpd";

		return "cmpw";
	case PPC_CMPL:
		if (doubleword)
			return "cmpld";

		return "cmplw";
	case PPC_CMPI:
		if (doubleword)
			return "cmpdi";

		return "cmpwi";
	case PPC_CMPLI:
		if (doubleword)
			return "cmpldi";

		return "cmplwi";
	case PPC_CROR:
		return "cror";
	case PPC_MTCTR:
		return "mtctr";
	case PPC_MFLR:
		return "mflr";
	case PPC_MTLR:
		return "mtlr";
	case PPC_BCTR:
		return "bctr";
	case PPC_BCTRL:
		return "bctrl";
	case PPC_BLR:
		return "blr";
	case PPC_NOP_AFTER_CALL:
		return "nop";
	case PPC_SYNC:
		return "sync";
	case PPC_LWSYNC:
		return "lwsync";
	case PPC_ISYNC:
		return "isync";
	case PPC_TRAP:
		return "trap";
	case PPC_FADD:
		if (single)
			return "fadds";

		return "fadd";
	case PPC_FSUB:
		if (single)
			return "fsubs";

		return "fsub";
	case PPC_FMUL:
		if (single)
			return "fmuls";

		return "fmul";
	case PPC_FDIV:
		if (single)
			return "fdivs";

		return "fdiv";
	case PPC_FNEG:
		return "fneg";
	case PPC_FABS:
		return "fabs";
	case PPC_FMR:
		return "fmr";
	case PPC_FRSP:
		return "frsp";
	case PPC_FCTIWZ:
		return "fctiwz";
	case PPC_FCTIDZ:
		return "fctidz";
	case PPC_FCFID:
		return "fcfid";
	default:
		break;
	}

	/* The other instructions are written by their own code. */
	return NULL;
}

/*
 * Returns the mnemonic of a load or a store of an access size: the byte,
 * halfword, word and doubleword forms.
 *
 * The opcode says which family: the displacement forms of the general
 * registers, the indexed forms, the update form, or the floating-point
 * forms.  An access size the family has no form for is an internal error.
 */
static const char *
ppc_access_mnemonic(
	const struct cg_inst *inst,
	unsigned size)
{
	/* A floating-point access is a single or a double. */
	if (inst->opcode == PPC_LFS)
		return "lfs";

	if (inst->opcode == PPC_LFD)
		return "lfd";

	if (inst->opcode == PPC_STFS)
		return "stfs";

	if (inst->opcode == PPC_STFD)
		return "stfd";

	/* The update form is the word and the doubleword only. */
	if (inst->opcode == PPC_STU) {
		if (size == 4)
			return "stwu";

		if (size == 8)
			return "stdu";
	}

	/* The displacement forms. */
	if (inst->opcode == PPC_LOAD) {
		if (size == 1)
			return "lbz";

		if (size == 2)
			return "lhz";

		if (size == 4)
			return "lwz";

		if (size == 8)
			return "ld";
	}

	if (inst->opcode == PPC_STORE) {
		if (size == 1)
			return "stb";

		if (size == 2)
			return "sth";

		if (size == 4)
			return "stw";

		if (size == 8)
			return "std";
	}

	/* The indexed forms. */
	if (inst->opcode == PPC_LOADX) {
		if (size == 1)
			return "lbzx";

		if (size == 2)
			return "lhzx";

		if (size == 4)
			return "lwzx";

		if (size == 8)
			return "ldx";
	}

	if (inst->opcode == PPC_STOREX) {
		if (size == 1)
			return "stbx";

		if (size == 2)
			return "sthx";

		if (size == 4)
			return "stwx";

		if (size == 8)
			return "stdx";
	}

	/* No form of that family has that size. */
	zc_internal_error(__FILE__, __LINE__, "memory access of a size the instruction has no form for");
	return NULL;
}

/*
 * Writes a load or a store.
 *
 * A load writes the register first and a store the register being stored
 * first, then the memory operand, as in the assembly syntax; the machine
 * function holds the memory operand first for a store.  An indexed form
 * names the base and the index register where the displacement would be.
 */
static void
ppc_emit_access(
	const struct ppc_emit_state *state,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const struct cg_operand *reg_operand;
	const struct cg_operand *mem_operand;
	int is_store;

	/* A store holds the memory operand first. */
	is_store = 0;
	if (inst->opcode == PPC_STORE || inst->opcode == PPC_STOREX || inst->opcode == PPC_STU || inst->opcode == PPC_STFS || inst->opcode == PPC_STFD)
		is_store = 1;

	if (inst->operand_count != 2)
		zc_internal_error(__FILE__, __LINE__, "load or store without two operands");

	reg_operand = &inst->op[0];
	mem_operand = &inst->op[1];
	if (is_store) {
		reg_operand = &inst->op[1];
		mem_operand = &inst->op[0];
	}

	if (reg_operand->kind != CG_OPD_REG || mem_operand->kind != CG_OPD_MEM)
		zc_internal_error(__FILE__, __LINE__, "load or store with operands of the wrong kinds");

	/* The mnemonic by the size of the memory access. */
	ppc_emit_mnemonic(out, ppc_access_mnemonic(inst, mem_operand->size));
	zc_buf_putc(out, '\t');
	ppc_emit_register(out, reg_operand->u.reg);
	zc_buf_puts(out, ", ");

	/* An indexed access names the two registers; the others the displacement and the base. */
	if (inst->opcode == PPC_LOADX || inst->opcode == PPC_STOREX) {
		if (mem_operand->u.mem.base == CG_REG_NONE || mem_operand->u.mem.index == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "indexed access without a base and an index");

		ppc_emit_register(out, mem_operand->u.mem.base);
		zc_buf_puts(out, ", ");
		ppc_emit_register(out, mem_operand->u.mem.index);
	} else {
		ppc_emit_operand(state, mem_operand, 0, out);
	}

	zc_buf_putc(out, '\n');
}

/*
 * Writes a conditional branch, or its far form: the branch on the
 * opposite condition over an unconditional branch to the target.
 *
 * The condition register field is named in front of the label unless it is
 * cr0.
 */
static void
ppc_emit_branch(
	const struct ppc_emit_state *state,
	const struct cg_inst *inst,
	int far_branch,
	struct zc_buf *out)
{
	unsigned condition;
	unsigned field;

	/* The field and the condition the branch tests. */
	field = (unsigned)inst->op[0].u.imm;
	condition = (unsigned)inst->op[1].u.imm;
	if (field > 7 || condition > 7)
		zc_internal_error(__FILE__, __LINE__, "branch with a condition register field or a condition out of range");

	/* A far branch jumps over the next word when the original condition does not hold, and the word goes to the target. */
	if (far_branch) {
		ppc_emit_mnemonic(out, ppc_branch_names[ppc_opposite_condition[condition]]);
		zc_buf_putc(out, '\t');
		if (field != 0)
			zc_buf_printf(out, "%%cr%u, ", field);

		zc_buf_puts(out, ".+8\n");
		ppc_emit_mnemonic(out, "b");
		zc_buf_putc(out, '\t');
		ppc_emit_operand(state, &inst->op[2], 0, out);
		zc_buf_putc(out, '\n');
		return;
	}

	/* A branch that reaches its target by itself. */
	ppc_emit_mnemonic(out, ppc_branch_names[condition]);
	zc_buf_putc(out, '\t');
	if (field != 0)
		zc_buf_printf(out, "%%cr%u, ", field);

	ppc_emit_operand(state, &inst->op[2], 0, out);
	zc_buf_putc(out, '\n');
}

/*
 * Writes the value of a condition as 0 or 1 in a register.
 *
 * The whole condition register is read into the destination, the wanted bit
 * is rotated to the lowest place and everything else cleared, and a
 * condition that is true when its bit is clear flips the result.
 *
 * Values referenced: [PEM32] 8 "mfcr" and "rlwinm" (bit n of the condition register, counted from
 * the most significant, is brought to bit 31 by a rotate left of n + 1).
 */
static void
ppc_emit_setcc(
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	unsigned field;
	unsigned condition;
	unsigned bit;

	/* The field and the condition, and the bit of the register they select. */
	field = (unsigned)inst->op[1].u.imm;
	condition = (unsigned)inst->op[2].u.imm;
	if (field > 7 || condition > 7)
		zc_internal_error(__FILE__, __LINE__, "set with a condition register field or a condition out of range");

	bit = field * 4 + ppc_condition_bit[condition];

	/* Reads the condition register. */
	ppc_emit_mnemonic(out, "mfcr");
	zc_buf_putc(out, '\t');
	ppc_emit_register(out, inst->op[0].u.reg);
	zc_buf_putc(out, '\n');

	/* Brings the bit to the lowest place and clears the rest. */
	ppc_emit_mnemonic(out, "rlwinm");
	zc_buf_putc(out, '\t');
	ppc_emit_register(out, inst->op[0].u.reg);
	zc_buf_puts(out, ", ");
	ppc_emit_register(out, inst->op[0].u.reg);
	zc_buf_printf(out, ", %u, 31, 31\n", (bit + 1) & 31U);

	/* A condition that holds when the bit is clear is the opposite of the bit. */
	if (ppc_condition_inverted[condition]) {
		ppc_emit_mnemonic(out, "xori");
		zc_buf_putc(out, '\t');
		ppc_emit_register(out, inst->op[0].u.reg);
		zc_buf_puts(out, ", ");
		ppc_emit_register(out, inst->op[0].u.reg);
		zc_buf_puts(out, ", 1\n");
	}
}

/*
 * Writes a reservation loop: the load-and-reserve of the word or the doubleword, the new value, the
 * store-conditional and the branch back to the reserve.
 *
 * The loop works in the registers the instruction selection fixed: r3 is the address, r4 the operand (the expected
 * value of a compare-and-exchange), r5 the old value of a read-modify-write (the new value of a
 * compare-and-exchange), r6 the new value of a read-modify-write (the value found by a compare-and-exchange).  The
 * labels are the numeric local labels 1 and 2, which the assembler resolves to the nearest one in each direction.
 * The 32-bit CPU has no doubleword reservation.  A byte and a halfword are written by the functions below.
 *
 * Values referenced: [PEM32] 8 "lwarx", "stwcx.", "cmpw", "subf" and E (the forms of an atomic update and of a
 * compare-and-swap); [PEM64] 8 "ldarx", "stdcx." and "cmpd".
 */
static void
ppc_emit_atomic_loop(
	const struct ppc_emit_state *state,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const char *reserve;
	const char *conditional;
	const char *compare;
	enum ir_rmw_op operation;
	unsigned size;

	/* The width is in the operand: a read-modify-write also carries its operation below it. */
	operation = IR_RMW_XCHG;
	if (inst->opcode == PPC_ATOMIC_RMW_LOOP) {
		operation = (enum ir_rmw_op)(inst->op[0].u.imm & 255);
		size = (unsigned)(inst->op[0].u.imm >> 8);
	} else {
		size = (unsigned)inst->op[0].u.imm;
	}

	/* A byte or a halfword is updated in the word that holds it. */
	if (size == 1 || size == 2) {
		if (inst->opcode == PPC_CMPXCHG_LOOP)
			ppc_emit_subword_cmpxchg(size, out);
		else
			ppc_emit_subword_rmw(operation, size, out);

		return;
	}

	/* A word or a doubleword; the doubleword forms exist on the 64-bit CPU only. */
	if (size != 4 && size != 8)
		zc_internal_error(__FILE__, __LINE__, "reservation loop of a size that is not a byte, a halfword, a word or a doubleword");

	if (size == 8 && !state->is_64)
		zc_internal_error(__FILE__, __LINE__, "doubleword reservation loop on the 32-bit CPU");

	/* The instructions of the width. */
	reserve = "lwarx";
	conditional = "stwcx.";
	compare = "cmpw";
	if (size == 8) {
		reserve = "ldarx";
		conditional = "stdcx.";
		compare = "cmpd";
	}

	/* The compare-and-exchange stores the new value only when the value found is the expected one. */
	if (inst->opcode == PPC_CMPXCHG_LOOP) {
		zc_buf_puts(out, "1:\n");
		zc_buf_printf(out, "\t%s\t%%r6, %%r0, %%r3\n", reserve);
		zc_buf_printf(out, "\t%s\t%%r6, %%r4\n", compare);
		zc_buf_puts(out, "\tbne\t2f\n");
		zc_buf_printf(out, "\t%s\t%%r5, %%r0, %%r3\n", conditional);
		zc_buf_puts(out, "\tbne\t1b\n");
		zc_buf_puts(out, "2:\n");
		return;
	}

	/* The read-modify-write reserves the old value, makes the new one from it and the operand, and stores it. */
	zc_buf_puts(out, "1:\n");
	zc_buf_printf(out, "\t%s\t%%r5, %%r0, %%r3\n", reserve);

	/* An exchange stores the operand itself; the others store the register the operation wrote. */
	switch (operation) {
	case IR_RMW_XCHG:
		zc_buf_printf(out, "\t%s\t%%r4, %%r0, %%r3\n", conditional);
		break;

	case IR_RMW_ADD:
		zc_buf_puts(out, "\tadd\t%r6, %r5, %r4\n");
		break;

	case IR_RMW_SUB:
		/* subf takes the subtrahend first: r6 = r5 - r4. */
		zc_buf_puts(out, "\tsubf\t%r6, %r4, %r5\n");
		break;

	case IR_RMW_AND:
		zc_buf_puts(out, "\tand\t%r6, %r5, %r4\n");
		break;

	case IR_RMW_OR:
		zc_buf_puts(out, "\tor\t%r6, %r5, %r4\n");
		break;

	case IR_RMW_XOR:
		zc_buf_puts(out, "\txor\t%r6, %r5, %r4\n");
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "read-modify-write operation that is not known");
		break;
	}

	if (operation != IR_RMW_XCHG)
		zc_buf_printf(out, "\t%s\t%%r6, %%r0, %%r3\n", conditional);

	zc_buf_puts(out, "\tbne\t1b\n");
}

/*
 * Returns the number of words of a reservation loop of a byte or a halfword, or 0 for a loop of a word or a
 * doubleword.
 *
 * The words are those of ppc_emit_subword_prologue (a halfword's mask takes one more), the part before the loop and
 * the loop of the operation, and the two that take the old value out of the word.
 */
static unsigned
ppc_subword_loop_words(
	const struct cg_inst *inst)
{
	unsigned size;
	unsigned words;
	unsigned operation;

	/* The width is in the operand: a read-modify-write also carries its operation below it. */
	operation = (unsigned)IR_RMW_XCHG;
	if (inst->opcode == PPC_ATOMIC_RMW_LOOP) {
		operation = (unsigned)(inst->op[0].u.imm & 255);
		size = (unsigned)(inst->op[0].u.imm >> 8);
	} else {
		size = (unsigned)inst->op[0].u.imm;
	}

	/* A word and a doubleword have their own counts. */
	if (size != 1 && size != 2)
		return 0;

	words = PPC_SUBWORD_PROLOGUE_WORDS + PPC_SUBWORD_EXTRACT_WORDS;
	if (size == 2)
		words++;

	/* The compare-and-exchange: three words that make the difference, then reserve, five words of the test and the store, and the branch back. */
	if (inst->opcode == PPC_CMPXCHG_LOOP)
		return words + 3U + 9U;

	/* An exchange, an or and an xor: the operand is shifted and cut to the mask; the loop is five words for the exchange (reserve, clear the object, put the new bits in, store-conditional, branch) and four for or and xor. */
	switch ((enum ir_rmw_op)operation) {
	case IR_RMW_XCHG:
		return words + 2U + 5U;

	case IR_RMW_OR:
	case IR_RMW_XOR:
		return words + 2U + 4U;

	/* An add and a subtract: the operand is shifted; the loop is reserve, the operation, the cut to the mask, the other bytes, their join, store-conditional and branch. */
	case IR_RMW_ADD:
	case IR_RMW_SUB:
		return words + 1U + 7U;

	/* An and: the operand is shifted and the bits outside the mask are set; the loop is reserve, and, store-conditional and branch. */
	default:
		return words + 3U + 4U;
	}
}

/*
 * Writes the part of a loop of a byte or a halfword that finds the word the object is in.
 *
 * r7 is the address of the word (the address less its low two bits), r8 is the number of bits the object is above
 * the lowest end of the word, and r0 is the mask of the object in place.  The CPU is big endian, so the object at
 * the lowest address is in the highest bits of the word: for a byte the shift is (3 - (address & 3)) * 8 and for a
 * halfword (2 - (address & 2)) * 8, and the subtraction from the highest place is an exclusive or because the
 * number of bits is a multiple of 8 and below it.  A word address is made by a subtract of the low bits so that it
 * is right on the 64-bit CPU too, where rlwinm clears the upper half.
 *
 * Values referenced: [PEM32] 3 "Byte ordering" (the byte of the lowest address is the most significant of its
 * word) and 8 "rlwinm", "subf", "xori", "addi", "slw".
 */
static void
ppc_emit_subword_prologue(
	unsigned size,
	struct zc_buf *out)
{
	/* The address of the word: the address less its low two bits. */
	zc_buf_puts(out, "\trlwinm\t%r7, %r3, 0, 30, 31\n");
	zc_buf_puts(out, "\tsubf\t%r7, %r7, %r3\n");

	/* The number of bits of the object above the lowest end of the word, counted from the big end of the word. */
	if (size == 1) {
		zc_buf_puts(out, "\trlwinm\t%r8, %r3, 3, 27, 28\n");
		zc_buf_puts(out, "\txori\t%r8, %r8, 24\n");
	} else {
		zc_buf_puts(out, "\trlwinm\t%r8, %r3, 3, 27, 27\n");
		zc_buf_puts(out, "\txori\t%r8, %r8, 16\n");
	}

	/* The mask of the object at the lowest end of the word, moved into place. */
	if (size == 1) {
		zc_buf_puts(out, "\tli\t%r0, 255\n");
	} else {
		zc_buf_puts(out, "\tli\t%r0, -1\n");
		zc_buf_puts(out, "\trlwinm\t%r0, %r0, 0, 16, 31\n");
	}

	zc_buf_puts(out, "\tslw\t%r0, %r0, %r8\n");
}

/*
 * Writes the loop of a read-modify-write of a byte or a halfword.
 *
 * r3 is the address and r4 the operand, as in the loops of a word; r5 gets the old value of the object (cut to its
 * width, upper bits clear).  r7, r8 and r0 are the word's address, the shift and the mask of the prologue, r6 holds
 * the operand moved into place, and r11 and r12 are the word read and the word to store.  Only the object's bits
 * change; the other bytes of the word are the ones read.
 *
 * Values referenced: [PEM32] 8 "lwarx", "stwcx.", "slw", "srw", "andc", "nor" and E.
 */
static void
ppc_emit_subword_rmw(
	enum ir_rmw_op operation,
	unsigned size,
	struct zc_buf *out)
{
	ppc_emit_subword_prologue(size, out);

	/* The operand in place: an and keeps the other bits of the word by setting them, the others cut the operand to the mask. */
	zc_buf_puts(out, "\tslw\t%r6, %r4, %r8\n");
	if (operation == IR_RMW_AND) {
		zc_buf_puts(out, "\tnor\t%r12, %r0, %r0\n");
		zc_buf_puts(out, "\tor\t%r6, %r6, %r12\n");
	} else if (operation != IR_RMW_ADD && operation != IR_RMW_SUB) {
		zc_buf_puts(out, "\tand\t%r6, %r6, %r0\n");
	}

	/* The word is reserved. */
	zc_buf_puts(out, "1:\n");
	zc_buf_puts(out, "\tlwarx\t%r11, %r0, %r7\n");

	/* The word to store: the other bytes as read, the object from the operation. */
	switch (operation) {
	case IR_RMW_XCHG:
		zc_buf_puts(out, "\tandc\t%r12, %r11, %r0\n");
		zc_buf_puts(out, "\tor\t%r12, %r12, %r6\n");
		break;

	case IR_RMW_ADD:
		zc_buf_puts(out, "\tadd\t%r12, %r11, %r6\n");
		zc_buf_puts(out, "\tand\t%r12, %r12, %r0\n");
		zc_buf_puts(out, "\tandc\t%r5, %r11, %r0\n");
		zc_buf_puts(out, "\tor\t%r12, %r12, %r5\n");
		break;

	case IR_RMW_SUB:
		/* subf takes the subtrahend first: r12 = r11 - r6. */
		zc_buf_puts(out, "\tsubf\t%r12, %r6, %r11\n");
		zc_buf_puts(out, "\tand\t%r12, %r12, %r0\n");
		zc_buf_puts(out, "\tandc\t%r5, %r11, %r0\n");
		zc_buf_puts(out, "\tor\t%r12, %r12, %r5\n");
		break;

	case IR_RMW_AND:
		zc_buf_puts(out, "\tand\t%r12, %r11, %r6\n");
		break;

	case IR_RMW_OR:
		zc_buf_puts(out, "\tor\t%r12, %r11, %r6\n");
		break;

	case IR_RMW_XOR:
		zc_buf_puts(out, "\txor\t%r12, %r11, %r6\n");
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "read-modify-write operation that is not known");
		break;
	}

	/* The word is stored if the reservation still holds, else the loop starts again. */
	zc_buf_puts(out, "\tstwcx.\t%r12, %r0, %r7\n");
	zc_buf_puts(out, "\tbne\t1b\n");

	/* The old value is the object's bits of the word read, brought to the lowest end. */
	zc_buf_puts(out, "\tsrw\t%r5, %r11, %r8\n");
	if (size == 1)
		zc_buf_puts(out, "\trlwinm\t%r5, %r5, 0, 24, 31\n");
	else
		zc_buf_puts(out, "\trlwinm\t%r5, %r5, 0, 16, 31\n");
}

/*
 * Writes the loop of a compare-and-exchange of a byte or a halfword.
 *
 * r3 is the address, r4 the expected value and r5 the new value, both of which stay as they are; r6 gets the value
 * found (cut to the width).  Few registers are free, so the new word is made from the word read by an exclusive or
 * with the difference of the expected value and the new one in place (r6, cut to the mask): the object's bits are
 * the expected ones when the exchange is made, and then become the new ones, while the other bytes stay.  The
 * expected value is put in place again in each round to be compared with the word read.
 *
 * Values referenced: [PEM32] 8 "lwarx", "stwcx.", "cmpwi", "xor", "slw", "srw" and E.
 */
static void
ppc_emit_subword_cmpxchg(
	unsigned size,
	struct zc_buf *out)
{
	ppc_emit_subword_prologue(size, out);

	/* The difference of the expected and the new value, in place and cut to the mask. */
	zc_buf_puts(out, "\txor\t%r6, %r4, %r5\n");
	zc_buf_puts(out, "\tslw\t%r6, %r6, %r8\n");
	zc_buf_puts(out, "\tand\t%r6, %r6, %r0\n");

	/* The word is reserved; its bits of the object are compared with the expected value in place. */
	zc_buf_puts(out, "1:\n");
	zc_buf_puts(out, "\tlwarx\t%r11, %r0, %r7\n");
	zc_buf_puts(out, "\tslw\t%r12, %r4, %r8\n");
	zc_buf_puts(out, "\txor\t%r12, %r12, %r11\n");
	zc_buf_puts(out, "\tand\t%r12, %r12, %r0\n");
	zc_buf_puts(out, "\tcmpwi\t%r12, 0\n");
	zc_buf_puts(out, "\tbne\t2f\n");

	/* They are the same: the object's bits become the new ones and the word is stored if the reservation still holds. */
	zc_buf_puts(out, "\txor\t%r12, %r11, %r6\n");
	zc_buf_puts(out, "\tstwcx.\t%r12, %r0, %r7\n");
	zc_buf_puts(out, "\tbne\t1b\n");

	/* The value found is the object's bits of the word read, brought to the lowest end. */
	zc_buf_puts(out, "2:\n");
	zc_buf_puts(out, "\tsrw\t%r6, %r11, %r8\n");
	if (size == 1)
		zc_buf_puts(out, "\trlwinm\t%r6, %r6, 0, 24, 31\n");
	else
		zc_buf_puts(out, "\trlwinm\t%r6, %r6, 0, 16, 31\n");
}

/*
 * Writes the indirect branch through a table of block offsets, and the table.
 *
 * The index (already range checked, the other bits of its register clear) is
 * scaled to a byte offset into r0.  The address of the table is found from the
 * address of the instruction that reads the link register after a branch
 * that is made to the next word, with the link register kept in r11 and
 * restored, so the function's own return address survives; r12 then holds the
 * address of the table, the entry (a signed distance from the table to its
 * block) is read, added and branched through the count register.  Only r0, r11
 * and r12 are used, and the index register is read once, first.
 *
 * The table follows the branch: a label and one word for each entry, which is
 * the distance from the label to the entry's block, so the table needs no
 * relocation.
 *
 * Values referenced: [PEM32] 8 "bcl" (BO 20 with BI 31 and a target of the next instruction is the
 * form that reads the address without upsetting the return prediction), "lwzx", "mtctr" and "bctr".
 */
static void
ppc_emit_table_jump(
	const struct ppc_emit_state *state,
	const struct cg_block *block,
	uint32_t inst_number,
	struct zc_buf *out)
{
	const struct cg_inst *jump;
	const struct cg_inst *entry;
	unsigned table_number;
	unsigned table_bytes;
	uint32_t entry_number;
	uint32_t block_total;

	jump = cg_inst_at(block, inst_number);
	table_number = (unsigned)jump->op[1].u.imm;

	/* The table starts after the words from the one that reads the address to the branch. */
	table_bytes = 28;
	if (state->is_64)
		table_bytes = 32;

	/* Scales the index to a byte offset, which frees the index register. */
	ppc_emit_mnemonic(out, "slwi");
	zc_buf_puts(out, "\t%r0, ");
	ppc_emit_register(out, jump->op[0].u.reg);
	zc_buf_puts(out, ", 2\n");

	/* Reads the address of the instruction after the branch, keeping the link register. */
	ppc_emit_line(out, "mflr\t%r11");
	ppc_emit_line(out, "bcl\t20, 31, .+4");
	ppc_emit_line(out, "mflr\t%r12");
	ppc_emit_line(out, "mtlr\t%r11");

	/* Moves that address to the start of the table, reads the entry and adds it. */
	zc_buf_printf(out, "\taddi\t%%r12, %%r12, %u\n", table_bytes);
	ppc_emit_line(out, "lwzx\t%r0, %r12, %r0");
	if (state->is_64)
		ppc_emit_line(out, "extsw\t%r0, %r0");

	ppc_emit_line(out, "add\t%r0, %r0, %r12");
	ppc_emit_line(out, "mtctr\t%r0");
	ppc_emit_line(out, "bctr");

	/* The table: its label, and for each entry the distance from the label to the block. */
	cg_emit_local_label(state->module, state->symbol, 'j', table_number, out);
	zc_buf_puts(out, ":\n");
	block_total = cg_inst_count(block);
	for (entry_number = inst_number + 1;
	     entry_number < block_total;
	     entry_number++) {
		entry = cg_inst_at(block, entry_number);
		if (entry->opcode != PPC_JT_TARGET)
			break;

		zc_buf_puts(out, "\t.long\t");
		ppc_emit_label(state, entry->op[0].u.block, out);
		zc_buf_putc(out, '-');
		cg_emit_local_label(state->module, state->symbol, 'j', table_number, out);
		zc_buf_putc(out, '\n');
	}
}

/*
 * Writes the sequence that puts an address made from the place of the code in a register: a call to the next word
 * (which reads the address without upsetting the return prediction), the read of the link register, and the addition of
 * the distance from that word to the target in two halves.
 *
 * A GOT_BASE has the table's start for its target and r30 for its register; a PCREL_ADDR names a symbol and an addend
 * as its second operand.  number names the label after the call, which no other instruction of the function shares.
 *
 * Values referenced: [PPC32ABI] 1.0, 5.2.5.2 (the PIC call stub's register r30 holds the _GLOBAL_OFFSET_TABLE_ pointer)
 * and 4.13.6 (R_PPC_REL16_HA and R_PPC_REL16_LO, which the assembler makes from a difference of labels); [PEM32] 8 "bcl".
 */
static void
ppc_emit_place_address(
	const struct ppc_emit_state *state,
	const struct cg_inst *inst,
	uint32_t number,
	struct zc_buf *out)
{
	int part;

	/* A table's pointer is made in r30 and the target is named by the table's symbol; any other address names its symbol. */
	if (inst->opcode == PPC_GOT_BASE) {
		if (inst->operand_count != 1 || inst->op[0].kind != CG_OPD_REG)
			zc_internal_error(__FILE__, __LINE__, "table pointer without a register");
	} else if (inst->operand_count != 2 || inst->op[0].kind != CG_OPD_REG || inst->op[1].kind != CG_OPD_SYM) {
		zc_internal_error(__FILE__, __LINE__, "place address without a register and a symbol");
	}

	/* The call to the next word, and the label there. */
	zc_buf_puts(out, "\tbcl\t20, 31, ");
	cg_emit_local_label(state->module, state->symbol, 'g', number, out);
	zc_buf_putc(out, '\n');
	cg_emit_local_label(state->module, state->symbol, 'g', number, out);
	zc_buf_puts(out, ":\n");

	/* The link register holds the label's address. */
	ppc_emit_mnemonic(out, "mflr");
	zc_buf_putc(out, '\t');
	ppc_emit_register(out, inst->op[0].u.reg);
	zc_buf_putc(out, '\n');

	/* The two halves of the distance from the label to the target. */
	for (part = 1;
	     part <= 2;
	     part++) {
		if (part == 1)
			ppc_emit_mnemonic(out, "addis");
		else
			ppc_emit_mnemonic(out, "addi");

		zc_buf_putc(out, '\t');
		ppc_emit_register(out, inst->op[0].u.reg);
		zc_buf_puts(out, ", ");
		ppc_emit_register(out, inst->op[0].u.reg);
		zc_buf_puts(out, ", (");
		if (inst->opcode == PPC_GOT_BASE) {
			zc_buf_puts(out, "_GLOBAL_OFFSET_TABLE_");
		} else {
			cg_emit_symbol_name(state->module, inst->op[1].u.sym.symbol, out);
			if (inst->op[1].u.sym.addend > 0)
				zc_buf_printf(out, "+%ld", (long)inst->op[1].u.sym.addend);
			else if (inst->op[1].u.sym.addend < 0)
				zc_buf_printf(out, "%ld", (long)inst->op[1].u.sym.addend);
		}

		zc_buf_putc(out, '-');
		cg_emit_local_label(state->module, state->symbol, 'g', number, out);
		if (part == 1)
			zc_buf_puts(out, ")@ha\n");
		else
			zc_buf_puts(out, ")@l\n");
	}
}

/*
 * Writes one instruction, which may be several lines.
 *
 * block_number is the block it is in, which tells whether a jump goes to the
 * next block, and far_branch whether a conditional branch is written in the
 * far form.
 */
static void
ppc_emit_inst(
	const struct ppc_emit_state *state,
	uint32_t block_number,
	const struct cg_inst *inst,
	int far_branch,
	struct zc_buf *out)
{
	const char *mnemonic;
	int part;

	/* The instructions written in their own way. */
	switch (inst->opcode) {
	case PPC_B:
		/* A jump to the next block falls through. */
		if (inst->op[0].u.block == block_number + 1)
			return;

		ppc_emit_mnemonic(out, "b");
		ppc_emit_operands(state, inst, 0, 1, 0, out);
		zc_buf_putc(out, '\n');
		return;

	case PPC_BC:
		ppc_emit_branch(state, inst, far_branch, out);
		return;

	case PPC_BL:
		/* The call that finds a thread-local block names the symbol in parentheses, which the linker's rewrite of the sequence needs. */
		if (inst->op[0].kind == CG_OPD_SYM && inst->op[0].u.sym.ref == CG_REF_TLS_GD) {
			ppc_emit_mnemonic(out, "bl");
			zc_buf_puts(out, "\t__tls_get_addr(");
			cg_emit_symbol_name(state->module, inst->op[0].u.sym.symbol, out);
			zc_buf_puts(out, "@tlsgd)");

			/* The 32-bit CPU reaches the function through the procedure linkage table. */
			if (!state->is_64)
				zc_buf_puts(out, "@plt");

			zc_buf_putc(out, '\n');
			return;
		}

		/* A call to a name the linker may send through the procedure linkage table says so. */
		ppc_emit_mnemonic(out, "bl");
		ppc_emit_operands(state, inst, 0, 1, 0, out);
		if (inst->op[0].kind == CG_OPD_SYM && inst->op[0].u.sym.ref == CG_REF_CALL && !state->is_64 && state->module->pic)
			zc_buf_puts(out, "@plt");

		zc_buf_putc(out, '\n');
		return;

	case PPC_SETCC:
		ppc_emit_setcc(inst, out);
		return;

	case PPC_LOAD:
	case PPC_STORE:
	case PPC_LOADX:
	case PPC_STOREX:
	case PPC_STU:
	case PPC_LFS:
	case PPC_LFD:
	case PPC_STFS:
	case PPC_STFD:
		ppc_emit_access(state, inst, out);
		return;

	case PPC_RLWINM:
	case PPC_RLWIMI:
		/* The mask is the begin and the end of the mask packed in one operand. */
		if (inst->operand_count != 4)
			zc_internal_error(__FILE__, __LINE__, "rotate with the wrong operand count");

		if (inst->opcode == PPC_RLWINM)
			ppc_emit_mnemonic(out, "rlwinm");
		else
			ppc_emit_mnemonic(out, "rlwimi");

		ppc_emit_operands(state, inst, 0, 3, 0, out);
		zc_buf_printf(out, ", %ld, %ld\n", (long)(inst->op[3].u.imm >> 8) & 31L, (long)inst->op[3].u.imm & 31L);
		return;

	case PPC_FCMPU:
		/* The floating-point compare writes cr1. */
		ppc_emit_mnemonic(out, "fcmpu");
		zc_buf_puts(out, "\t%cr1, ");
		ppc_emit_operand(state, &inst->op[0], 0, out);
		zc_buf_puts(out, ", ");
		ppc_emit_operand(state, &inst->op[1], 0, out);
		zc_buf_putc(out, '\n');
		return;

	case PPC_CR6_SET:
		ppc_emit_line(out, "creqv\t6, 6, 6");
		return;

	case PPC_CR6_CLEAR:
		ppc_emit_line(out, "crxor\t6, 6, 6");
		return;

	case PPC_TOC_RESTORE:
		ppc_emit_line(out, "ld\t%r2, 24(%r1)");
		return;

	case PPC_BLR:
		/* The mask of the result registers the return reads is for the allocator, not for the text. */
		ppc_emit_line(out, "blr");
		return;

	case PPC_BCTRL:
		/* The packed argument counts are for the allocator, not for the text. */
		ppc_emit_line(out, "bctrl");
		return;

	case PPC_ALLOCA_ADDR:
		/* The block starts above the outgoing arguments, which the frame layout measured. */
		if (inst->operand_count != 2 || inst->op[1].kind != CG_OPD_IMM)
			zc_internal_error(__FILE__, __LINE__, "dynamic allocation address without a frame offset");

		ppc_emit_mnemonic(out, "addi");
		zc_buf_putc(out, '\t');
		ppc_emit_register(out, inst->op[0].u.reg);
		zc_buf_printf(out, ", %%r1, %ld\n", (long)inst->op[1].u.imm);
		return;

	case PPC_JT_TARGET:
		zc_internal_error(__FILE__, __LINE__, "jump table entry outside a jump table");
		return;

	case PPC_ATOMIC_RMW_LOOP:
	case PPC_CMPXCHG_LOOP:
		ppc_emit_atomic_loop(state, inst, out);
		return;

	case PPC_LWARX:
	case PPC_STWCX:
	case PPC_LDARX:
	case PPC_STDCX:
		zc_internal_error(__FILE__, __LINE__, "opcode has no text yet");
		return;

	default:
		break;
	}

	/* An address half names its symbol with the modifier of the half; an address of a slot must have been resolved. */
	part = 0;
	if (inst->opcode == PPC_ADDIS || inst->opcode == PPC_LIS)
		part = 1;
	else if (inst->opcode == PPC_ADDI)
		part = 2;

	if (inst->opcode == PPC_ADDI && inst->operand_count == 2)
		zc_internal_error(__FILE__, __LINE__, "address of memory that is not resolved");

	/* The remaining instructions are their mnemonic and their operands in order. */
	mnemonic = ppc_plain_mnemonic(inst);
	if (mnemonic == NULL)
		zc_internal_error(__FILE__, __LINE__, "opcode has no text");

	ppc_emit_mnemonic(out, mnemonic);
	if (inst->operand_count > 0)
		ppc_emit_operands(state, inst, 0, inst->operand_count, part, out);

	zc_buf_putc(out, '\n');
}
