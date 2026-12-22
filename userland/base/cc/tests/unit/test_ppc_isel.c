/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the instruction selection the two PowerPC CPUs share.
 *
 * The functions under test are the shared core (ppc_isel_word_op,
 * ppc_isel_load_store, ppc_isel_branch, ppc_isel_switch, ppc_isel_constant,
 * ppc_operand_info and ppc_successors), which a CPU's own lowering calls for
 * each IR instruction.  Each test therefore carries a small lowering loop of
 * its own: it makes the registers, blocks and slots of the function, calls
 * the core for the instructions the core owns, and fuses a comparison with
 * the branch after it as a CPU's lowering does.  Everything is done for the
 * word sizes 4 and 8.
 *
 * Three kinds of check are made.  The MIR text of small functions is compared
 * with a text written by hand from the selection rules: operands are written
 * destination first, "vN" is virtual register N (the registers of the IR
 * function first, in order, then the temporaries the selection makes),
 * "%name" a physical register, ".N" the size of the register or of the
 * access in bytes, "sN" a frame slot and "$name" a symbol.  The operand
 * information of every opcode is checked against a table written by hand.
 * And the MIR of many functions is run on a small machine written from the
 * instruction descriptions of the PowerPC books (the upper half of a
 * register of the 64-bit CPU is scrambled after a word operation whose
 * result is undefined there, and the narrow parameters carry random bits
 * above their width), and the result is compared with what C computes for
 * the same operation.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/* A 64-bit number from its two halves (C90 has no 64-bit constants). */
#define Q(high, low)	((((uint64_t)(high)) << 32) | (uint64_t)(low))

/* The names of the condition bits of a branch or a set, indexed by enum ppc_cond. */
static const char *const condition_names[8] = {
	"lt", "ge", "gt", "le", "eq", "ne", "un", "nu"
};

/* Which IR operations a successfully lowered test function used; the last test reads it. */
static unsigned char covered_operations[IR_UNREACHABLE + 1];

/* The most distinct virtual registers of one class that one instruction read, over every function lowered. */
static unsigned most_uses_in_one_class;

/* The number of the next scratch function name, so that every case has its own. */
static unsigned function_counter;

static unsigned count_opcode(const struct cg_func *func, uint32_t opcode);

/* Returns the name of a machine opcode. */
static const char *
opcode_name(
	uint32_t opcode)
{
	switch (opcode) {
	case PPC_LI: return "LI";
	case PPC_LIS: return "LIS";
	case PPC_ADDI: return "ADDI";
	case PPC_ADDIS: return "ADDIS";
	case PPC_ADD: return "ADD";
	case PPC_ADDC: return "ADDC";
	case PPC_ADDE: return "ADDE";
	case PPC_ADDZE: return "ADDZE";
	case PPC_SUBF: return "SUBF";
	case PPC_SUBFC: return "SUBFC";
	case PPC_SUBFE: return "SUBFE";
	case PPC_SUBFZE: return "SUBFZE";
	case PPC_SUBFIC: return "SUBFIC";
	case PPC_NEG: return "NEG";
	case PPC_MULL: return "MULL";
	case PPC_MULLI: return "MULLI";
	case PPC_MULHWU: return "MULHWU";
	case PPC_DIVS: return "DIVS";
	case PPC_DIVU: return "DIVU";
	case PPC_AND: return "AND";
	case PPC_ANDC: return "ANDC";
	case PPC_OR: return "OR";
	case PPC_XOR: return "XOR";
	case PPC_NOR: return "NOR";
	case PPC_ANDI_DOT: return "ANDI_DOT";
	case PPC_ORI: return "ORI";
	case PPC_ORIS: return "ORIS";
	case PPC_XORI: return "XORI";
	case PPC_XORIS: return "XORIS";
	case PPC_SL: return "SL";
	case PPC_SR: return "SR";
	case PPC_SRA: return "SRA";
	case PPC_SRAI: return "SRAI";
	case PPC_RLWINM: return "RLWINM";
	case PPC_RLWIMI: return "RLWIMI";
	case PPC_RLDICL: return "RLDICL";
	case PPC_RLDICR: return "RLDICR";
	case PPC_EXTSB: return "EXTSB";
	case PPC_EXTSH: return "EXTSH";
	case PPC_EXTSW: return "EXTSW";
	case PPC_MR: return "MR";
	case PPC_CMP: return "CMP";
	case PPC_CMPL: return "CMPL";
	case PPC_CMPI: return "CMPI";
	case PPC_CMPLI: return "CMPLI";
	case PPC_SETCC: return "SETCC";
	case PPC_CROR: return "CROR";
	case PPC_LOAD: return "LOAD";
	case PPC_STORE: return "STORE";
	case PPC_LOADX: return "LOADX";
	case PPC_STOREX: return "STOREX";
	case PPC_STU: return "STU";
	case PPC_LFS: return "LFS";
	case PPC_LFD: return "LFD";
	case PPC_STFS: return "STFS";
	case PPC_STFD: return "STFD";
	case PPC_B: return "B";
	case PPC_BC: return "BC";
	case PPC_BL: return "BL";
	case PPC_BCTR: return "BCTR";
	case PPC_BCTRL: return "BCTRL";
	case PPC_BLR: return "BLR";
	case PPC_MTCTR: return "MTCTR";
	case PPC_MFLR: return "MFLR";
	case PPC_MTLR: return "MTLR";
	case PPC_JMP_TABLE: return "JMP_TABLE";
	case PPC_JT_TARGET: return "JT_TARGET";
	case PPC_CR6_SET: return "CR6_SET";
	case PPC_CR6_CLEAR: return "CR6_CLEAR";
	case PPC_TOC_RESTORE: return "TOC_RESTORE";
	case PPC_NOP_AFTER_CALL: return "NOP_AFTER_CALL";
	case PPC_ALLOCA_ADDR: return "ALLOCA_ADDR";
	case PPC_GOT_BASE: return "GOT_BASE";
	case PPC_PCREL_ADDR: return "PCREL_ADDR";
	case PPC_FADD: return "FADD";
	case PPC_FSUB: return "FSUB";
	case PPC_FMUL: return "FMUL";
	case PPC_FDIV: return "FDIV";
	case PPC_FNEG: return "FNEG";
	case PPC_FABS: return "FABS";
	case PPC_FMR: return "FMR";
	case PPC_FCMPU: return "FCMPU";
	case PPC_FRSP: return "FRSP";
	case PPC_FCTIWZ: return "FCTIWZ";
	case PPC_FCTIDZ: return "FCTIDZ";
	case PPC_FCFID: return "FCFID";
	case PPC_LWARX: return "LWARX";
	case PPC_STWCX: return "STWCX";
	case PPC_LDARX: return "LDARX";
	case PPC_STDCX: return "STDCX";
	case PPC_SYNC: return "SYNC";
	case PPC_LWSYNC: return "LWSYNC";
	case PPC_ISYNC: return "ISYNC";
	case PPC_TRAP: return "TRAP";
	case PPC_ATOMIC_RMW_LOOP: return "ATOMIC_RMW_LOOP";
	case PPC_CMPXCHG_LOOP: return "CMPXCHG_LOOP";
	default: return "?";
	}
}

/* Writes one register operand: a virtual register as vN, a physical one by its name. */
static void
print_register(
	struct zc_buf *out,
	cg_reg reg)
{
	/* A virtual register is numbered from CG_VREG_BASE. */
	if (reg >= CG_VREG_BASE) {
		zc_buf_printf(out, "v%u", (unsigned)(reg - CG_VREG_BASE));
		return;
	}

	/* The general registers, the floating registers, r0, then the special ones. */
	if (reg >= PPC_R1 && reg <= PPC_R31)
		zc_buf_printf(out, "%%r%u", (unsigned)(reg - PPC_R1 + 1));
	else if (reg >= PPC_F0 && reg <= PPC_F31)
		zc_buf_printf(out, "%%f%u", (unsigned)(reg - PPC_F0));
	else if (reg == PPC_R0)
		zc_buf_puts(out, "%r0");
	else if (reg == PPC_LR)
		zc_buf_puts(out, "%lr");
	else if (reg == PPC_CTR)
		zc_buf_puts(out, "%ctr");
	else if (reg == PPC_XER)
		zc_buf_puts(out, "%xer");
	else if (reg >= PPC_CR0 && reg <= PPC_CR7)
		zc_buf_printf(out, "%%cr%u", (unsigned)(reg - PPC_CR0));
	else
		zc_buf_puts(out, "%?");
}

/* Writes the name of a symbol and its addend. */
static void
print_symbol(
	struct zc_buf *out,
	const struct ir_module *module,
	uint32_t symbol,
	int64_t addend)
{
	const struct ir_symbol *definition;

	/* The operands count symbols from 1. */
	definition = ir_symbol_at(module, symbol - 1);
	zc_buf_printf(out, "$%s", definition->name);
	if (addend != 0)
		zc_buf_printf(out, "%+ld", (long)addend);
}

/* Writes one operand of an instruction. */
static void
print_operand(
	struct zc_buf *out,
	const struct ir_module *module,
	const struct cg_inst *inst,
	unsigned position)
{
	const struct cg_operand *operand;
	unsigned long packed;

	operand = &inst->op[position];

	/* The condition of a branch or a set, the packed mask of a rotate, the mask of a return and the packed registers of a call are not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_BC && position == 1) {
		zc_buf_printf(out, "cr%ld.%s", (long)inst->op[0].u.imm, condition_names[operand->u.imm & 7]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_BC && position == 0)
		return;

	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_SETCC && position == 2) {
		zc_buf_printf(out, "cr%ld.%s", (long)inst->op[1].u.imm, condition_names[operand->u.imm & 7]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_SETCC && position == 1)
		return;

	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_RLWINM && position == 3) {
		zc_buf_printf(out, "mb=%ld me=%ld", (long)(operand->u.imm >> 8), (long)(operand->u.imm & 255));
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_BLR) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && (inst->opcode == PPC_BL || inst->opcode == PPC_BCTRL)) {
		packed = (unsigned long)operand->u.imm;
		zc_buf_printf(out, "{gpr=%lu fpr=%lu}", packed & 15UL, (packed >> 4) & 15UL);
		return;
	}

	/* Writes the operand by its kind. */
	switch (operand->kind) {
	case CG_OPD_REG:
		print_register(out, operand->u.reg);
		zc_buf_printf(out, ".%u", operand->size);
		break;

	case CG_OPD_IMM:
		zc_buf_printf(out, "$%ld", (long)operand->u.imm);
		break;

	case CG_OPD_MEM:
		zc_buf_putc(out, '[');
		if (operand->u.mem.slot >= 0)
			zc_buf_printf(out, "s%ld", (long)operand->u.mem.slot);
		else
			print_register(out, operand->u.mem.base);

		zc_buf_printf(out, "%+ld", (long)operand->u.mem.disp);
		zc_buf_printf(out, "].%u", operand->size);
		break;

	case CG_OPD_SYM:
		print_symbol(out, module, operand->u.sym.symbol, operand->u.sym.addend);
		zc_buf_puts(out, operand->u.sym.ref == CG_REF_CALL ? " call" : " pcrel");
		break;

	case CG_OPD_BLOCK:
		zc_buf_printf(out, "b%u", (unsigned)operand->u.block);
		break;

	default:
		zc_buf_puts(out, "?");
		break;
	}
}

/* Writes the machine function, one instruction a line, from block 1 on (block 0 only jumps to block 1). */
static void
print_function(
	struct zc_buf *out,
	const struct ir_module *module,
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	int first;

	/* Each block in order, each instruction of it in order. */
	for (block_number = 1;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			zc_buf_printf(out, "%u: %s", (unsigned)block_number, opcode_name(inst->opcode));
			first = 1;
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				/* The cr number operands of a branch and a set are folded into the condition. */
				if (inst->opcode == PPC_BC && position == 0)
					continue;

				if (inst->opcode == PPC_SETCC && position == 1)
					continue;

				if (first)
					zc_buf_putc(out, ' ');
				else
					zc_buf_puts(out, ", ");

				first = 0;
				print_operand(out, module, inst, position);
			}

			zc_buf_putc(out, '\n');
		}
	}

	/* Ends the text so that it can be compared as a string. */
	zc_buf_putc(out, 0);
}

/* Joins lines (ended by NULL) into one text, each ended by a newline. */
static void
join_lines(
	struct zc_buf *out,
	const char *const *lines)
{
	size_t number;

	/* Appends each line and its newline. */
	for (number = 0;
	     lines[number] != NULL;
	     number++) {
		zc_buf_puts(out, lines[number]);
		zc_buf_putc(out, '\n');
	}
}

/* Compares two texts line by line and reports the first line that differs, naming the case. */
static void
compare_text(
	const char *name,
	const char *actual,
	const char *expected)
{
	char actual_line[256];
	char expected_line[256];
	size_t length;
	unsigned line_number;
	unsigned long failures_before;

	line_number = 1;
	failures_before = check_failures;

	/* Walks both texts a line at a time; a text that ends early differs from one that goes on. */
	while (*actual != '\0' || *expected != '\0') {
		length = strcspn(actual, "\n");
		if (length > sizeof(actual_line) - 1)
			length = sizeof(actual_line) - 1;

		memcpy(actual_line, actual, length);
		actual_line[length] = '\0';
		actual += strcspn(actual, "\n");
		if (*actual == '\n')
			actual++;

		length = strcspn(expected, "\n");
		if (length > sizeof(expected_line) - 1)
			length = sizeof(expected_line) - 1;

		memcpy(expected_line, expected, length);
		expected_line[length] = '\0';
		expected += strcspn(expected, "\n");
		if (*expected == '\n')
			expected++;

		CHECK_STR(actual_line, expected_line);
		if (check_failures != failures_before) {
			printf("  in case %s, line %u\n", name, line_number);
			return;
		}

		line_number++;
	}
}

/*
 * One IR function under test, with the pieces a CPU's lowering keeps while
 * it works: the module, the machine function being made, the maps from IR
 * registers and slots and the state the core reads.
 */
struct fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func out;
	struct ppc_isel isel;
	const struct ir_func *ir;
	unsigned word;
	int parsed;
	int lowered;
	cg_reg *vreg_map;
	int32_t *slot_map;
	unsigned *use_count;
	const struct ir_inst **folded;
	int pairs_ready;
	uint64_t call_stack_start;
};

/* The way the tests make the address of a symbol: a constant that names the symbol, so that the text and the run both see it. */
static void
test_symbol_address(
	struct ppc_isel *isel,
	cg_reg dest,
	uint32_t symbol,
	int64_t offset)
{
	struct cg_inst *inst;
	struct cg_block *block;

	/* The address of symbol n is 0x30000 + 0x100 * n + offset, made by a load immediate of a register (the tests keep it below 0x7fff by using the symbol number only). */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, PPC_LI, 2, NULL);
	inst->op[0] = cg_opd_reg(dest, isel->variant.word);
	inst->op[1] = cg_opd_imm((int64_t)symbol * 256 + offset, 8);
}

/* Counts one operand's register in the use counts. */
static void
note_use(
	unsigned *use_count,
	const struct ir_operand *operand)
{
	if (operand->kind == IR_OPD_VREG)
		use_count[operand->u.vreg]++;
}

/* Counts the uses of every IR register of the function. */
static void
count_uses(
	struct fixture *fx)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	unsigned argument;

	/* Every operand of every instruction, and the operands of a call. */
	for (block_number = 0;
	     block_number < ir_block_count(fx->ir);
	     block_number++) {
		block = ir_block_at(fx->ir, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			for (position = 0;
			     position < 3;
			     position++)
				note_use(fx->use_count, &inst->a[position]);

			if (inst->call != NULL) {
				note_use(fx->use_count, &inst->call->callee);
				for (argument = 0;
				     argument < inst->call->arg_count;
				     argument++)
					note_use(fx->use_count, &inst->call->args[argument].value);
			}
		}
	}
}

/* Tells whether an instruction's operand 0 is the address of the memory an access reads or writes. */
static int
is_memory_access(
	const struct ir_inst *inst)
{
	if (inst->op == IR_LOAD || inst->op == IR_STORE)
		return 1;

	if (inst->op == IR_MEMCPY || inst->op == IR_MEMSET)
		return 1;

	/* Succeeded: no memory access. */
	return 0;
}

/* Finds the slot addresses that are used once, as the address of a load or a store, and records them as folded. */
static void
find_folded_addresses(
	struct fixture *fx)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned count;

	/* Candidates: the result of a slotaddr read once, and that once as the first operand of a memory access. */
	for (block_number = 0;
	     block_number < ir_block_count(fx->ir);
	     block_number++) {
		block = ir_block_at(fx->ir, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op != IR_SLOTADDR)
				continue;

			if (fx->use_count[inst->result] != 1)
				continue;

			fx->folded[inst->result] = inst;
		}
	}

	/* A candidate read by anything but the first operand of an access is not folded. */
	for (block_number = 0;
	     block_number < ir_block_count(fx->ir);
	     block_number++) {
		block = ir_block_at(fx->ir, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			for (count = 0;
			     count < 3;
			     count++) {
				if (inst->a[count].kind != IR_OPD_VREG)
					continue;

				if (is_memory_access(inst) && count == 0)
					continue;

				fx->folded[inst->a[count].u.vreg] = NULL;
			}
		}
	}
}

/* Lowers one IR instruction the way a CPU's lowering would, with the core. */
static int
lower_instruction(
	struct fixture *fx,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	struct cg_block *block;
	struct cg_inst *machine;
	cg_reg result;

	/* Calls the core by the operation. */
	switch (inst->op) {
	case IR_COPY:
	case IR_CONST:
	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_NEG:
	case IR_NOT:
	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
		ppc_isel_word_op(&fx->isel, inst);
		break;

	case IR_ICMP:
		/* A comparison read once, by the branch right after it, is fused with it. */
		fx->isel.fused_compare = NULL;
		if (next != NULL && next->op == IR_CBR && next->a[0].kind == IR_OPD_VREG &&
		    next->a[0].u.vreg == inst->result && fx->use_count[inst->result] == 1)
			fx->isel.fused_compare = inst;

		ppc_isel_word_op(&fx->isel, inst);
		break;

	case IR_LOAD:
	case IR_STORE:
	case IR_MEMCPY:
	case IR_MEMSET:
		ppc_isel_load_store(&fx->isel, inst);
		break;

	case IR_SLOTADDR:
		/* A folded address makes no instruction; any other is the address of the slot in a register. */
		if (fx->folded[inst->result] == NULL) {
			result = fx->vreg_map[inst->result];
			block = cg_block_at(&fx->out, fx->isel.current);
			machine = cg_append(block, PPC_ADDI, 2, NULL);
			machine->op[0] = cg_opd_reg(result, fx->word);
			machine->op[1] = cg_opd_slot((uint32_t)fx->slot_map[inst->slot], 0, fx->word);
		}
		break;

	case IR_GLOBALADDR:
		result = fx->vreg_map[inst->result];
		test_symbol_address(&fx->isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		break;

	case IR_BR:
	case IR_CBR:
	case IR_UNREACHABLE:
	case IR_RET:
		ppc_isel_branch(&fx->isel, inst);
		break;

	case IR_SWITCH:
		ppc_isel_switch(&fx->isel, inst);
		break;

	default:
		printf("  the test lowering has no operation %s\n", ir_op_name(inst->op));
		return -1;
	}

	covered_operations[inst->op] = 1;

	/* Succeeded: the instruction is in machine form. */
	return 0;
}

/* Tells whether an IR type lives in a pair of registers on the 32-bit CPU. */
static int
is_pair_type(
	enum ir_type type)
{
	if (type == IR_I64)
		return 1;

	/* Succeeded: every other type has a register of its own. */
	return 0;
}

/* Frees what a fixture holds. */
static void
fixture_free(
	struct fixture *fx)
{
	free(fx->vreg_map);
	free(fx->slot_map);
	free(fx->use_count);
	free((void *)fx->folded);
	if (fx->pairs_ready)
		cg_pair_map_free(&fx->isel.pairs);

	if (fx->lowered || fx->parsed)
		cg_func_free(&fx->out);

	ir_module_free(&fx->module);
	zc_arena_free(&fx->arena);
	memset(fx, 0, sizeof(*fx));
}

/* Parses IR text into a fresh module of the target of the word size. */
static void
fixture_parse_text(
	struct fixture *fx,
	unsigned word,
	const char *text,
	size_t length)
{
	const struct zc_target *target;
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	fx->word = word;
	zc_diag_init(&fx->diag, "test_ppc_isel", NULL);
	zc_arena_init(&fx->arena, 0);
	target = &zc_target_ppc32;
	if (word == 8)
		target = &zc_target_ppc64;

	ir_module_init(&fx->module, target, &fx->diag);

	/* Reads the text. */
	status = ir_parse(text, length, "case.ir", &fx->module);
	CHECK_I64(status, 0);
	if (status == 0)
		fx->parsed = 1;
}

/* Parses IR text given as lines ended by NULL. */
static void
fixture_parse(
	struct fixture *fx,
	unsigned word,
	const char *const *lines)
{
	struct zc_buf text;

	/* Joins the lines and reads them. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	fixture_parse_text(fx, word, (const char *)text.data, text.length);
	zc_buf_free(&text);
}

/* Finds the IR function of the given name. */
static const struct ir_func *
fixture_function(
	struct fixture *fx,
	const char *name)
{
	uint32_t symbol;

	/* The symbol of the function and its body. */
	symbol = ir_symbol_find(&fx->module, name);
	CHECK(symbol != IR_NONE);
	if (symbol == IR_NONE)
		return NULL;

	return ir_symbol_at(&fx->module, symbol)->func;
}

/* Adds a virtual register to a list of registers read, once. */
static void
add_read(
	cg_reg *seen,
	unsigned *seen_count,
	cg_reg reg)
{
	unsigned other;

	/* A physical register is not counted. */
	if (reg < CG_VREG_BASE)
		return;

	/* A register already in the list is the same read. */
	for (other = 0;
	     other < *seen_count;
	     other++) {
		if (seen[other] == reg)
			return;
	}

	seen[*seen_count] = reg;
	(*seen_count)++;
}

/* Counts the distinct virtual registers of each class that one instruction reads, and keeps the largest count. */
static void
note_register_reads(
	const struct cg_func *func,
	const struct cg_inst *inst)
{
	struct cg_operand_info info;
	cg_reg seen[2 * CG_MAX_OPERANDS];
	unsigned seen_count;
	unsigned class_counts[2];
	unsigned position;
	unsigned other;
	unsigned reg_class;

	/* Asks the target the way the allocator does. */
	ppc_operand_info(inst, &info);

	/* Collects the registers read by register operands and as the base or index of memory operands. */
	seen_count = 0;
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind == CG_OPD_REG && (info.flags[position] & (CG_USE | CG_EARLY_DEF)) != 0)
			add_read(seen, &seen_count, inst->op[position].u.reg);

		if (inst->op[position].kind == CG_OPD_MEM) {
			add_read(seen, &seen_count, inst->op[position].u.mem.base);
			add_read(seen, &seen_count, inst->op[position].u.mem.index);
		}
	}

	/* Counts them by class. */
	class_counts[0] = 0;
	class_counts[1] = 0;
	for (other = 0;
	     other < seen_count;
	     other++) {
		reg_class = cg_vreg_class(func, seen[other]);
		class_counts[reg_class]++;
	}

	/* Keeps the largest count. */
	for (reg_class = 0;
	     reg_class < 2;
	     reg_class++) {
		if (class_counts[reg_class] > most_uses_in_one_class)
			most_uses_in_one_class = class_counts[reg_class];
	}
}

/* Lowers the named function, builds its flow graph and checks the machine rules of the result. */
static void
fixture_lower(
	struct fixture *fx,
	const char *name)
{
	const struct cg_target_ops *ops;
	const struct ir_block *block;
	const struct cg_block *machine_block;
	struct cg_block *entry;
	struct cg_inst *jump;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t vreg_number;
	uint32_t slot_number;
	const struct ir_slot *slot;
	enum ir_type type;
	int status;

	/* Finds the IR function and starts the machine function. */
	fx->ir = fixture_function(fx, name);
	if (fx->ir == NULL)
		return;

	ops = &p32_cg_target_ops;
	if (fx->word == 8)
		ops = &p64_cg_target_ops;

	cg_func_init(&fx->out, &fx->arena, name);
	fx->parsed = 1;

	/* Gives every IR register its machine register (the registers of the function are the first ones, in order), and every slot its frame slot. */
	fx->vreg_map = calloc((size_t)fx->ir->vreg_count + 1, sizeof(cg_reg));
	fx->use_count = calloc((size_t)fx->ir->vreg_count + 1, sizeof(unsigned));
	fx->folded = calloc((size_t)fx->ir->vreg_count + 1, sizeof(const struct ir_inst *));
	fx->slot_map = calloc((size_t)fx->ir->slots.count + 1, sizeof(int32_t));
	for (vreg_number = 1;
	     vreg_number <= fx->ir->vreg_count;
	     vreg_number++) {
		type = ir_vreg_type(fx->ir, vreg_number);
		if (type == IR_F32 || type == IR_F64)
			fx->vreg_map[vreg_number] = cg_vreg_new(&fx->out, PPC_CLASS_FPR);
		else if (type == IR_I64 && fx->word == 4)
			fx->vreg_map[vreg_number] = CG_REG_NONE;
		else if (type == IR_VOID || type == IR_BLK)
			fx->vreg_map[vreg_number] = CG_REG_NONE;
		else
			fx->vreg_map[vreg_number] = cg_vreg_new(&fx->out, PPC_CLASS_GPR);
	}

	for (slot_number = 0;
	     slot_number < fx->ir->slots.count;
	     slot_number++) {
		slot = zc_vec_at(&fx->ir->slots, slot_number);
		fx->slot_map[slot_number] = (int32_t)cg_slot_new(&fx->out, slot->size, slot->align);
	}

	count_uses(fx);
	find_folded_addresses(fx);

	/* The state the core reads. */
	memset(&fx->isel, 0, sizeof(fx->isel));
	fx->isel.out = &fx->out;
	fx->isel.module = &fx->module;
	fx->isel.func = fx->ir;
	fx->isel.diag = &fx->diag;
	fx->isel.arena = &fx->arena;
	fx->isel.variant.word = fx->word;
	fx->isel.variant.target = fx->module.target;
	fx->isel.vreg_map = fx->vreg_map;
	fx->isel.slot_map = fx->slot_map;
	fx->isel.use_count = fx->use_count;
	fx->isel.folded_address = fx->folded;
	fx->isel.symbol_address = test_symbol_address;
	fx->isel.hidden_return = CG_REG_NONE;
	fx->isel.max_call_stack = fx->call_stack_start;
	fx->isel.block_base = 1;

	/* A 64-bit value on the 32-bit CPU lives in two registers, the low half first. */
	if (fx->word == 4) {
		cg_pair_map_init(&fx->isel.pairs, &fx->out, fx->ir, PPC_CLASS_GPR, is_pair_type);
		fx->pairs_ready = 1;
	}

	/* The entry block jumps to the first IR block, which is block 1; every IR block n is block n + 1. */
	entry = cg_block_new(&fx->out);
	for (block_number = 0;
	     block_number < ir_block_count(fx->ir);
	     block_number++)
		cg_block_new(&fx->out);

	jump = cg_append(entry, PPC_B, 1, NULL);
	jump->op[0] = cg_opd_block(1);

	/* Lowers each IR block into its machine block. */
	status = 0;
	for (block_number = 0;
	     block_number < ir_block_count(fx->ir);
	     block_number++) {
		block = ir_block_at(fx->ir, block_number);
		fx->isel.current = block_number + 1;
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			if (lower_instruction(fx, ir_inst_at(block, inst_number), inst_number + 1 < ir_inst_count(block) ? ir_inst_at(block, inst_number + 1) : NULL) != 0)
				status = -1;
		}
	}

	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* The flow graph and the rules the allocator relies on. */
	cg_func_compute_cfg(&fx->out, ops);
	status = cg_verify(&fx->out, ops, 0, &fx->diag);
	CHECK_I64(status, 0);
	fx->lowered = 1;

	/* Counts what one instruction reads. */
	for (block_number = 0;
	     block_number < cg_block_count(&fx->out);
	     block_number++) {
		machine_block = cg_block_at(&fx->out, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(machine_block);
		     inst_number++)
			note_register_reads(&fx->out, cg_inst_at(machine_block, inst_number));
	}
}

/*
 * A small machine that runs the MIR the core makes, written from the
 * descriptions of the instructions in the PowerPC books (word forms: the
 * low 32 bits; doubleword forms: all 64).  The registers are 32 bits wide
 * for word size 4 and 64 for word size 8.  The results of the instructions
 * whose upper half is undefined on the 64-bit CPU (multiply, divide and the
 * shifts of a word) get random bits there, so a consumer that reads them
 * is caught.
 */

/* The address of the first byte of the machine's memory. */
#define GUEST_BASE		0x20000U

/* The size of the machine's memory in bytes: a data area, then the frame slots. */
#define GUEST_SIZE		0x4000U

/* Where the frame slots start inside the memory. */
#define GUEST_SLOTS		0x3000U

/* The most instructions one run may execute. */
#define RUN_LIMIT		100000U

/* The state of one run. */
struct machine {
	unsigned word;
	uint64_t *regs;
	size_t reg_count;
	int lt;
	int gt;
	int eq;
	uint64_t noise;
	uint8_t memory[GUEST_SIZE];
	uint64_t slot_address[16];
	const struct ir_module *module;
	const struct cg_func *func;
	char error[96];
};

/* Returns the next pseudo-random number (xorshift64). */
static uint64_t
next_random(
	uint64_t *state)
{
	uint64_t value;

	value = *state;
	value ^= value << 13;
	value ^= value >> 7;
	value ^= value << 17;
	*state = value;

	/* Succeeded: the number. */
	return value;
}

/* Returns the mask of the bits a register of the machine holds. */
static uint64_t
word_mask(
	const struct machine *m)
{
	if (m->word == 8)
		return ~(uint64_t)0;

	/* Succeeded: 32 bits. */
	return 0xffffffffU;
}

/* Sign-extends the low 32 bits of a value. */
static int64_t
sx32(
	uint64_t value)
{
	uint32_t low;

	low = (uint32_t)(value & 0xffffffffU);
	if ((low & 0x80000000U) != 0)
		return (int64_t)low - (int64_t)((uint64_t)1 << 32);

	/* Succeeded: a non-negative value. */
	return (int64_t)low;
}

/* Reads a register. */
static uint64_t
reg_get(
	const struct machine *m,
	cg_reg reg)
{
	if (reg >= m->reg_count)
		return 0;

	/* Succeeded: the value. */
	return m->regs[reg] & word_mask(m);
}

/* Writes a register. */
static void
reg_put(
	struct machine *m,
	cg_reg reg,
	uint64_t value)
{
	if (reg >= m->reg_count) {
		strcpy(m->error, "register out of range");
		return;
	}

	m->regs[reg] = value & word_mask(m);
}

/* Writes a register with an undefined upper half: a word result of an instruction of the 64-bit CPU that leaves it undefined. */
static void
reg_put_word(
	struct machine *m,
	cg_reg reg,
	uint64_t value,
	unsigned size)
{
	if (m->word == 8 && size == 4)
		value = (value & 0xffffffffU) | (next_random(&m->noise) << 32);

	reg_put(m, reg, value);
}

/* Returns the value of a register operand. */
static uint64_t
opd_get(
	const struct machine *m,
	const struct cg_inst *inst,
	unsigned position)
{
	if (inst->op[position].kind == CG_OPD_REG)
		return reg_get(m, inst->op[position].u.reg);

	/* Succeeded: an immediate. */
	return (uint64_t)inst->op[position].u.imm;
}

/* Returns the effective address of a memory operand. */
static uint64_t
effective_address(
	const struct machine *m,
	const struct cg_operand *operand)
{
	uint64_t base;

	/* A frame slot has an address chosen at the start of the run; any other base is a register. */
	if (operand->u.mem.slot >= 0)
		base = m->slot_address[operand->u.mem.slot];
	else
		base = reg_get(m, operand->u.mem.base);

	/* Succeeded: the address, modulo the word. */
	return (base + (uint64_t)operand->u.mem.disp) & word_mask(m);
}

/* Returns the index in the memory of an address and size, or -1 when it is outside. */
static long
guest_index(
	uint64_t address,
	unsigned size)
{
	if (address < GUEST_BASE || address + size > (uint64_t)GUEST_BASE + GUEST_SIZE)
		return -1;

	/* Succeeded: the offset. */
	return (long)(address - GUEST_BASE);
}

/* Reads size bytes at an address, big endian. */
static uint64_t
guest_read(
	struct machine *m,
	uint64_t address,
	unsigned size)
{
	uint64_t value;
	long index;
	unsigned number;

	index = guest_index(address, size);
	if (index < 0) {
		strcpy(m->error, "load outside the memory");
		return 0;
	}

	value = 0;
	for (number = 0;
	     number < size;
	     number++)
		value = (value << 8) | m->memory[index + (long)number];

	/* Succeeded: the value. */
	return value;
}

/* Writes size bytes at an address, big endian. */
static void
guest_write(
	struct machine *m,
	uint64_t address,
	unsigned size,
	uint64_t value)
{
	long index;
	unsigned number;

	index = guest_index(address, size);
	if (index < 0) {
		strcpy(m->error, "store outside the memory");
		return;
	}

	for (number = 0;
	     number < size;
	     number++)
		m->memory[index + (long)number] = (uint8_t)(value >> (8 * (size - 1 - number)));
}

/* Returns the mask of the bits start to end, numbered from the most significant bit of a field of width bits (wrapping when start is above end). */
static uint64_t
mask_bits(
	unsigned start,
	unsigned end,
	unsigned width)
{
	uint64_t mask;
	unsigned number;

	mask = 0;
	for (number = 0;
	     number < width;
	     number++) {
		if (start <= end) {
			if (number >= start && number <= end)
				mask |= (uint64_t)1 << (width - 1 - number);
		} else {
			if (number >= start || number <= end)
				mask |= (uint64_t)1 << (width - 1 - number);
		}
	}

	/* Succeeded: the mask. */
	return mask;
}

/* Rotates a 64-bit value left. */
static uint64_t
rotate64(
	uint64_t value,
	unsigned count)
{
	count &= 63U;
	if (count == 0)
		return value;

	/* Succeeded: the rotated value. */
	return (value << count) | (value >> (64 - count));
}

/* Sets cr0 from a comparison of two values: signed or unsigned, on words or doublewords. */
static void
compare_values(
	struct machine *m,
	uint64_t left,
	uint64_t right,
	unsigned size,
	int is_signed)
{
	int64_t signed_left;
	int64_t signed_right;

	/* A word compare looks at the low 32 bits only. */
	if (size == 4) {
		left &= 0xffffffffU;
		right &= 0xffffffffU;
		signed_left = sx32(left);
		signed_right = sx32(right);
	} else {
		signed_left = (int64_t)left;
		signed_right = (int64_t)right;
	}

	if (is_signed) {
		m->lt = signed_left < signed_right;
		m->gt = signed_left > signed_right;
		m->eq = signed_left == signed_right;
	} else {
		m->lt = left < right;
		m->gt = left > right;
		m->eq = left == right;
	}
}

/* Tells whether the condition holds for cr0. */
static int
condition_holds(
	const struct machine *m,
	int64_t condition)
{
	switch (condition) {
	case PPC_CC_LT: return m->lt;
	case PPC_CC_GE: return !m->lt;
	case PPC_CC_GT: return m->gt;
	case PPC_CC_LE: return !m->gt;
	case PPC_CC_EQ: return m->eq;
	case PPC_CC_NE: return !m->eq;
	default: return 0;
	}
}

/* Checks that an immediate or a displacement of an instruction fits the field it is written in; returns 0, or -1 with the error set. */
static int
check_fields(
	struct machine *m,
	const struct cg_inst *inst)
{
	int64_t value;
	unsigned position;
	unsigned count;
	int is_signed16;
	int is_unsigned16;

	is_signed16 = 0;
	is_unsigned16 = 0;
	position = 2;
	switch (inst->opcode) {
	case PPC_LI:
	case PPC_LIS:
		position = 1;
		is_signed16 = 1;
		break;

	case PPC_ADDI:
		if (inst->op[1].kind != CG_OPD_MEM)
			is_signed16 = 1;
		break;

	case PPC_ADDIS:
	case PPC_SUBFIC:
	case PPC_MULLI:
		is_signed16 = 1;
		break;

	case PPC_CMPI:
		position = 1;
		is_signed16 = 1;
		break;

	case PPC_ORI:
	case PPC_ORIS:
	case PPC_XORI:
	case PPC_XORIS:
	case PPC_ANDI_DOT:
		is_unsigned16 = 1;
		break;

	case PPC_CMPLI:
		position = 1;
		is_unsigned16 = 1;
		break;

	default:
		break;
	}

	/* A field of 16 signed or unsigned bits. */
	if (is_signed16 || is_unsigned16) {
		if (inst->op[position].kind != CG_OPD_IMM) {
			strcpy(m->error, "immediate field is no immediate");
			return -1;
		}

		value = inst->op[position].u.imm;
		if (is_signed16 && (value < -32768 || value > 32767)) {
			sprintf(m->error, "%s immediate %ld out of 16 signed bits", opcode_name(inst->opcode), (long)value);
			return -1;
		}

		if (is_unsigned16 && (value < 0 || value > 65535)) {
			sprintf(m->error, "%s immediate %ld out of 16 unsigned bits", opcode_name(inst->opcode), (long)value);
			return -1;
		}
	}

	/* The rotate fields. */
	if (inst->opcode == PPC_RLWINM) {
		if (inst->op[2].u.imm < 0 || inst->op[2].u.imm > 31 || (inst->op[3].u.imm >> 8) > 31 || (inst->op[3].u.imm & 255) > 31) {
			strcpy(m->error, "rlwinm field out of range");
			return -1;
		}
	}

	if (inst->opcode == PPC_RLDICL || inst->opcode == PPC_RLDICR) {
		if (inst->op[2].u.imm < 0 || inst->op[2].u.imm > 63 || inst->op[3].u.imm < 0 || inst->op[3].u.imm > 63) {
			strcpy(m->error, "rotate field out of range");
			return -1;
		}
	}

	if (inst->opcode == PPC_SRAI) {
		if (inst->op[2].u.imm < 0 || inst->op[2].u.imm >= (int64_t)(inst->op[0].size * 8)) {
			strcpy(m->error, "srai count out of range");
			return -1;
		}
	}

	/* The displacement of a load or a store: 16 signed bits, a multiple of 4 for a doubleword. */
	if (inst->opcode == PPC_LOAD || inst->opcode == PPC_STORE) {
		count = inst->opcode == PPC_LOAD ? 1 : 0;
		value = inst->op[count].u.mem.disp;
		if (value < -32768 || value > 32767) {
			sprintf(m->error, "displacement %ld out of 16 signed bits", (long)value);
			return -1;
		}

		if (inst->op[count].size == 8 && (value & 3) != 0) {
			sprintf(m->error, "doubleword displacement %ld is not a multiple of 4", (long)value);
			return -1;
		}
	}

	/* Succeeded: every field fits. */
	return 0;
}

/* Executes one MIR instruction other than a control transfer: returns 0, or -1 with the error set. */
static int
execute_data(
	struct machine *m,
	const struct cg_inst *inst)
{
	uint64_t a;
	uint64_t b;
	uint64_t result;
	uint64_t count;
	unsigned size;
	int64_t signed_a;
	int64_t signed_b;
	const char *name;
	unsigned long length;
	unsigned long position;

	size = 8;
	if (inst->operand_count > 0 && inst->op[0].kind == CG_OPD_REG)
		size = inst->op[0].size;

	/* The fields of the instruction must fit the encoding. */
	if (check_fields(m, inst) != 0)
		return -1;

	/* Executes by the opcode. */
	switch (inst->opcode) {
	case PPC_LI:
		reg_put(m, inst->op[0].u.reg, (uint64_t)inst->op[1].u.imm);
		break;

	case PPC_LIS:
		reg_put(m, inst->op[0].u.reg, (uint64_t)(inst->op[1].u.imm * 65536));
		break;

	case PPC_ADDI:
		if (inst->op[1].kind == CG_OPD_MEM)
			reg_put(m, inst->op[0].u.reg, effective_address(m, &inst->op[1]));
		else
			reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + (uint64_t)inst->op[2].u.imm);
		break;

	case PPC_ADDIS:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + (uint64_t)(inst->op[2].u.imm * 65536));
		break;

	case PPC_ADD:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + opd_get(m, inst, 2));
		break;

	case PPC_SUBF:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 2) - opd_get(m, inst, 1));
		break;

	case PPC_SUBFIC:
		reg_put(m, inst->op[0].u.reg, (uint64_t)inst->op[2].u.imm - opd_get(m, inst, 1));
		break;

	case PPC_NEG:
		reg_put(m, inst->op[0].u.reg, (uint64_t)0 - opd_get(m, inst, 1));
		break;

	case PPC_MULL:
	case PPC_MULLI:
		a = opd_get(m, inst, 1);
		b = opd_get(m, inst, 2);
		reg_put_word(m, inst->op[0].u.reg, a * b, size);
		break;

	case PPC_DIVS:
	case PPC_DIVU:
		a = opd_get(m, inst, 1);
		b = opd_get(m, inst, 2);
		if (size == 4) {
			signed_a = sx32(a);
			signed_b = sx32(b);
			a &= 0xffffffffU;
			b &= 0xffffffffU;
		} else {
			signed_a = (int64_t)a;
			signed_b = (int64_t)b;
		}

		/* A zero divisor, or the most negative value over -1, has no defined result and the test programs avoid it. */
		if (b == 0 || (inst->opcode == PPC_DIVS && signed_b == -1 && (size == 8 ? a == ((uint64_t)1 << 63) : a == 0x80000000U))) {
			result = 0;
		} else if (inst->opcode == PPC_DIVS) {
			result = (uint64_t)(signed_a / signed_b);
		} else {
			result = a / b;
		}

		reg_put_word(m, inst->op[0].u.reg, result, size);
		break;

	case PPC_AND:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) & opd_get(m, inst, 2));
		break;

	case PPC_OR:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) | opd_get(m, inst, 2));
		break;

	case PPC_XOR:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) ^ opd_get(m, inst, 2));
		break;

	case PPC_NOR:
		reg_put(m, inst->op[0].u.reg, ~(opd_get(m, inst, 1) | opd_get(m, inst, 2)));
		break;

	case PPC_ANDI_DOT:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) & (uint64_t)inst->op[2].u.imm);
		break;

	case PPC_ORI:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) | (uint64_t)inst->op[2].u.imm);
		break;

	case PPC_ORIS:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) | ((uint64_t)inst->op[2].u.imm << 16));
		break;

	case PPC_XORI:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) ^ (uint64_t)inst->op[2].u.imm);
		break;

	case PPC_XORIS:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) ^ ((uint64_t)inst->op[2].u.imm << 16));
		break;

	case PPC_SL:
	case PPC_SR:
	case PPC_SRA:
		a = opd_get(m, inst, 1);
		count = opd_get(m, inst, 2);
		if (size == 4) {
			/* slw, srw, sraw: the count is the low 6 bits, and 32 or more shifts everything out. */
			count &= 0x3fU;
			a &= 0xffffffffU;
			signed_a = sx32(a);
			if (inst->opcode == PPC_SL)
				result = count >= 32 ? 0 : (a << count);
			else if (inst->opcode == PPC_SR)
				result = count >= 32 ? 0 : (a >> count);
			else
				result = count >= 32 ? (uint64_t)(signed_a < 0 ? -1 : 0) : (uint64_t)(signed_a >> count);
		} else {
			/* sld, srd, srad: the count is the low 7 bits, and 64 or more shifts everything out. */
			count &= 0x7fU;
			signed_a = (int64_t)a;
			if (inst->opcode == PPC_SL)
				result = count >= 64 ? 0 : (a << count);
			else if (inst->opcode == PPC_SR)
				result = count >= 64 ? 0 : (a >> count);
			else
				result = count >= 64 ? (uint64_t)(signed_a < 0 ? -1 : 0) : (uint64_t)(signed_a >> count);
		}

		reg_put_word(m, inst->op[0].u.reg, result, size);
		break;

	case PPC_SRAI:
		a = opd_get(m, inst, 1);
		count = (uint64_t)inst->op[2].u.imm;
		if (size == 4)
			result = (uint64_t)(sx32(a) >> count);
		else
			result = (uint64_t)((int64_t)a >> count);

		reg_put_word(m, inst->op[0].u.reg, result, size);
		break;

	case PPC_RLWINM:
		a = opd_get(m, inst, 1) & 0xffffffffU;
		if (m->word == 8) {
			result = rotate64((a << 32) | a, (unsigned)inst->op[2].u.imm) & mask_bits((unsigned)(inst->op[3].u.imm >> 8) + 32, (unsigned)(inst->op[3].u.imm & 255) + 32, 64);
		} else {
			count = (uint64_t)inst->op[2].u.imm & 31U;
			result = count == 0 ? a : (((a << count) | (a >> (32 - count))) & 0xffffffffU);
			result &= mask_bits((unsigned)(inst->op[3].u.imm >> 8), (unsigned)(inst->op[3].u.imm & 255), 32);
		}

		reg_put(m, inst->op[0].u.reg, result);
		break;

	case PPC_RLDICL:
		result = rotate64(opd_get(m, inst, 1), (unsigned)inst->op[2].u.imm) & mask_bits((unsigned)inst->op[3].u.imm, 63, 64);
		reg_put(m, inst->op[0].u.reg, result);
		break;

	case PPC_RLDICR:
		result = rotate64(opd_get(m, inst, 1), (unsigned)inst->op[2].u.imm) & mask_bits(0, (unsigned)inst->op[3].u.imm, 64);
		reg_put(m, inst->op[0].u.reg, result);
		break;

	case PPC_EXTSB:
		reg_put(m, inst->op[0].u.reg, (uint64_t)(((int64_t)(opd_get(m, inst, 1) & 0xffU) ^ 0x80) - 0x80));
		break;

	case PPC_EXTSH:
		reg_put(m, inst->op[0].u.reg, (uint64_t)(((int64_t)(opd_get(m, inst, 1) & 0xffffU) ^ 0x8000) - 0x8000));
		break;

	case PPC_EXTSW:
		reg_put(m, inst->op[0].u.reg, (uint64_t)sx32(opd_get(m, inst, 1)));
		break;

	case PPC_MR:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1));
		break;

	case PPC_CMP:
		compare_values(m, opd_get(m, inst, 0), opd_get(m, inst, 1), inst->op[0].size, 1);
		break;

	case PPC_CMPL:
		compare_values(m, opd_get(m, inst, 0), opd_get(m, inst, 1), inst->op[0].size, 0);
		break;

	case PPC_CMPI:
		compare_values(m, opd_get(m, inst, 0), (uint64_t)inst->op[1].u.imm, inst->op[0].size, 1);
		break;

	case PPC_CMPLI:
		compare_values(m, opd_get(m, inst, 0), (uint64_t)inst->op[1].u.imm, inst->op[0].size, 0);
		break;

	case PPC_SETCC:
		reg_put(m, inst->op[0].u.reg, condition_holds(m, inst->op[2].u.imm) ? 1U : 0U);
		break;

	case PPC_LOAD:
		reg_put(m, inst->op[0].u.reg, guest_read(m, effective_address(m, &inst->op[1]), inst->op[1].size));
		break;

	case PPC_STORE:
		guest_write(m, effective_address(m, &inst->op[0]), inst->op[0].size, opd_get(m, inst, 1));
		break;

	case PPC_NOP_AFTER_CALL:
		break;

	case PPC_BL:
		/* The two library functions the lowering may call. */
		name = ir_symbol_at(m->module, inst->op[0].u.sym.symbol - 1)->name;
		a = reg_get(m, PPC_R3);
		b = reg_get(m, PPC_R4);
		length = (unsigned long)reg_get(m, PPC_R5);
		if (strcmp(name, "memcpy") == 0) {
			for (position = 0;
			     position < length;
			     position++)
				guest_write(m, a + position, 1, guest_read(m, b + position, 1));
		} else if (strcmp(name, "memset") == 0) {
			for (position = 0;
			     position < length;
			     position++)
				guest_write(m, a + position, 1, b & 0xffU);
		} else {
			strcpy(m->error, "call of an unknown function");
		}
		break;

	default:
		sprintf(m->error, "no semantics for %s", opcode_name(inst->opcode));
		return -1;
	}

	/* Succeeded unless an access went wrong. */
	if (m->error[0] != '\0')
		return -1;

	return 0;
}

/*
 * Runs a lowered function until it returns: 0 with the registers r3 and r4
 * in the machine, or -1 with the error text set.
 */
static int
run_function(
	struct machine *m)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned long steps;
	uint32_t target;

	block_number = 0;
	inst_number = 0;
	steps = 0;

	/* Executes instructions one at a time, following branches. */
	for (;;) {
		steps++;
		if (steps > RUN_LIMIT) {
			strcpy(m->error, "step limit");
			return -1;
		}

		block = cg_block_at(m->func, block_number);
		if (inst_number >= cg_inst_count(block)) {
			strcpy(m->error, "fell off the end of a block");
			return -1;
		}

		inst = cg_inst_at(block, inst_number);
		switch (inst->opcode) {
		case PPC_B:
			block_number = inst->op[0].u.block;
			inst_number = 0;
			break;

		case PPC_BC:
			if (condition_holds(m, inst->op[1].u.imm)) {
				block_number = inst->op[2].u.block;
				inst_number = 0;
			} else {
				inst_number++;
			}
			break;

		case PPC_JMP_TABLE:
			target = (uint32_t)reg_get(m, inst->op[0].u.reg);
			if (inst_number + 1 + target >= cg_inst_count(block)) {
				strcpy(m->error, "jump table index out of range");
				return -1;
			}

			block_number = cg_inst_at(block, inst_number + 1 + target)->op[0].u.block;
			inst_number = 0;
			break;

		case PPC_BLR:
			return 0;

		default:
			if (execute_data(m, inst) != 0)
				return -1;

			inst_number++;
			break;
		}
	}
}

/* Writes a 64-bit value as hexadecimal text (C90 has no portable 64-bit printf). */
static void
format_hex(
	char *text,
	uint64_t value)
{
	sprintf(text, "0x%lx%08lx", (unsigned long)(value >> 32), (unsigned long)(value & 0xffffffffU));
}

/* Returns the IR name of the integer type of the given width. */
static const char *
type_text(
	unsigned bits)
{
	if (bits == 8)
		return "i8";

	if (bits == 16)
		return "i16";

	if (bits == 32)
		return "i32";

	/* Succeeded: the 64-bit type. */
	return "i64";
}

/* Returns the low bits of a value as an unsigned number. */
static uint64_t
cut(
	uint64_t value,
	unsigned bits)
{
	if (bits >= 64)
		return value;

	/* Succeeded: the bits below the width. */
	return value & (((uint64_t)1 << bits) - 1);
}

/* Returns the low bits of a value as a signed number. */
static int64_t
signed_cut(
	uint64_t value,
	unsigned bits)
{
	uint64_t low;

	low = cut(value, bits);
	if (bits < 64 && (low & ((uint64_t)1 << (bits - 1))) != 0)
		return (int64_t)low - (int64_t)((uint64_t)1 << bits);

	/* Succeeded: the value as it is. */
	return (int64_t)low;
}

/* The values every operation is tried with: the edges of the widths and of the 16-bit immediates. */
static const uint64_t edge_values[] = {
	0, 1, 2, 3, 5, 7, 8, 15, 16, 31, 32, 63, 64, 100,
	0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000, 0x12345,
	0x7fffffffU, 0x80000000U, 0xffffffffU, 0xfffffffeU, 0xffff8000U, 0xffff7fffU,
	Q(0xffffffffU, 0xffffffffU), Q(0xffffffffU, 0xfffffffeU), Q(0xffffffffU, 0xffff8000U),
	Q(1, 0), Q(0x01234567U, 0x89abcdefU), Q(0x7fffffffU, 0xffffffffU), Q(0x80000000U, 0)
};

#define EDGE_COUNT (sizeof(edge_values) / sizeof(edge_values[0]))

/* The immediates the constant forms are tried with. */
static const uint64_t immediate_values[] = {
	0, 1, 2, 3, 7, 255, 256, 0x7fff, 0x8000, 0xffff, 0x10000, 0x12345, 0x7fff0000U, 0xffff0000U,
	0x80000000U, 0xffffffffU, 0xffff8000U, Q(0xffffffffU, 0xffff8000U), Q(0xffffffffU, 0xffffffffU),
	Q(1, 0), Q(0x01234567U, 0x89abcdefU), Q(0x80000000U, 0), 0xf0, 0xf000000fU, 0x00f00000U
};

#define IMMEDIATE_COUNT (sizeof(immediate_values) / sizeof(immediate_values[0]))

/* Makes the state of a machine for a lowered function: registers, memory, frame slots. */
static void
machine_start(
	struct machine *m,
	const struct fixture *fx,
	uint64_t seed)
{
	uint32_t number;
	uint64_t offset;
	const struct cg_slot *slot;
	unsigned align;

	memset(m, 0, sizeof(*m));
	m->word = fx->word;
	m->func = &fx->out;
	m->module = &fx->module;
	m->noise = seed | 1U;
	m->reg_count = (size_t)CG_VREG_BASE + fx->out.vreg_count + 8;
	m->regs = calloc(m->reg_count, sizeof(uint64_t));

	/* The frame slots sit one after another in the slot area, each aligned. */
	offset = GUEST_SLOTS;
	for (number = 0;
	     number < cg_slot_count(&fx->out) && number < 16;
	     number++) {
		slot = cg_slot_at(&fx->out, number);
		align = slot->align;
		if (align == 0)
			align = 1;

		offset = (offset + align - 1) / align * align;
		m->slot_address[number] = GUEST_BASE + offset;
		offset += slot->size;
	}
}

/* Frees the state of a machine. */
static void
machine_end(
	struct machine *m)
{
	free(m->regs);
	m->regs = NULL;
}

/* Gives the nth parameter of the IR function a value; a narrow one gets random bits above its width. */
static void
machine_param(
	struct machine *m,
	const struct fixture *fx,
	unsigned number,
	uint64_t value)
{
	const struct ir_param *param;
	unsigned bits;
	uint64_t noise;

	param = zc_vec_at(&fx->ir->params, number);
	bits = ir_type_size(param->type) * 8;
	value = cut(value, bits);
	noise = next_random(&m->noise);
	if (bits < 64)
		value |= noise << bits;

	reg_put(m, fx->vreg_map[param->vreg], value);
}

/* Runs the lowered function after the caller gave it its parameters: returns 0 and the registers r3 and r4, or -1. */
static int
machine_run(
	struct machine *m,
	uint64_t *r3,
	uint64_t *r4)
{
	int status;

	status = run_function(m);
	if (status != 0) {
		printf("  run failed: %s\n", m->error);
		return -1;
	}

	*r3 = reg_get(m, PPC_R3);
	*r4 = reg_get(m, PPC_R4);

	/* Succeeded: the result registers. */
	return 0;
}

/*
 * What C computes for an integer operation of the IR on values of the given
 * width.  Returns 0 when the operation has no defined result for the
 * operands (a zero divisor, the most negative value over -1, a shift by the
 * width or more).
 */
static int
reference_binary(
	const char *op,
	unsigned bits,
	uint64_t a,
	uint64_t b,
	uint64_t *result)
{
	uint64_t ua;
	uint64_t ub;
	int64_t sa;
	int64_t sb;
	uint64_t minimum;

	ua = cut(a, bits);
	ub = cut(b, bits);
	sa = signed_cut(a, bits);
	sb = signed_cut(b, bits);
	minimum = (uint64_t)1 << (bits - 1);

	if (strcmp(op, "add") == 0)
		*result = cut(ua + ub, bits);
	else if (strcmp(op, "sub") == 0)
		*result = cut(ua - ub, bits);
	else if (strcmp(op, "mul") == 0)
		*result = cut(ua * ub, bits);
	else if (strcmp(op, "and") == 0)
		*result = ua & ub;
	else if (strcmp(op, "or") == 0)
		*result = ua | ub;
	else if (strcmp(op, "xor") == 0)
		*result = ua ^ ub;
	else if (strcmp(op, "udiv") == 0 || strcmp(op, "urem") == 0) {
		if (ub == 0)
			return 0;

		if (op[1] == 'd')
			*result = ua / ub;
		else
			*result = ua % ub;
	} else if (strcmp(op, "sdiv") == 0 || strcmp(op, "srem") == 0) {
		if (ub == 0 || (sb == -1 && ua == minimum))
			return 0;

		if (op[1] == 'd')
			*result = cut((uint64_t)(sa / sb), bits);
		else
			*result = cut((uint64_t)(sa % sb), bits);
	} else if (strcmp(op, "shl") == 0) {
		if (ub >= bits)
			return 0;

		*result = cut(ua << ub, bits);
	} else if (strcmp(op, "lshr") == 0) {
		if (ub >= bits)
			return 0;

		*result = ua >> ub;
	} else if (strcmp(op, "ashr") == 0) {
		if (ub >= bits)
			return 0;

		*result = cut((uint64_t)(sa >> ub), bits);
	} else {
		return 0;
	}

	/* Succeeded: a defined result. */
	return 1;
}

/* Runs a lowered function of two parameters and compares the result with the expected one, over the sets of values. */
static void
check_binary_function(
	struct fixture *fx,
	const char *label,
	const char *op,
	unsigned bits,
	int has_first_immediate,
	int has_second_immediate,
	uint64_t immediate)
{
	struct machine m;
	uint64_t r3;
	uint64_t r4;
	uint64_t expected;
	uint64_t a;
	uint64_t b;
	unsigned first;
	unsigned second;
	int defined;
	unsigned long failures_before;

	failures_before = check_failures;

	/* Every pair of values; an operand that is an immediate is the immediate itself. */
	for (first = 0;
	     first < EDGE_COUNT;
	     first++) {
		for (second = 0;
		     second < EDGE_COUNT;
		     second++) {
			a = edge_values[first];
			b = edge_values[second];
			if (has_second_immediate) {
				if (second != 0)
					continue;

				b = immediate;
			}

			if (has_first_immediate) {
				if (second != 0)
					continue;

				b = a;
				a = immediate;
			}

			defined = reference_binary(op, bits, a, b, &expected);
			if (!defined)
				continue;

			machine_start(&m, fx, a ^ (b << 7) ^ Q(0x9e3779b9U, 0x7f4a7c15U));
			if (has_first_immediate) {
				machine_param(&m, fx, 0, b);
			} else if (has_second_immediate) {
				machine_param(&m, fx, 0, a);
			} else {
				machine_param(&m, fx, 0, a);
				machine_param(&m, fx, 1, b);
			}

			if (machine_run(&m, &r3, &r4) != 0) {
				CHECK(0);
				machine_end(&m);
				printf("  in case %s\n", label);
				return;
			}

			machine_end(&m);
			CHECK_U64(cut(r3, bits), expected);
			if (check_failures != failures_before) {
				printf("  in case %s: a=%lx%08lx b=%lx%08lx\n", label, (unsigned long)(a >> 32), (unsigned long)(a & 0xffffffffU), (unsigned long)(b >> 32), (unsigned long)(b & 0xffffffffU));
				return;
			}
		}
	}
}

/* Builds, lowers and checks one binary operation in one form. */
static void
semantic_binary(
	unsigned word,
	const char *op,
	unsigned bits,
	int form,
	uint64_t immediate)
{
	struct fixture fx;
	char name[32];
	char text[512];
	char number[32];
	char label[128];
	const char *type;

	/* form 0: two registers; 1: a constant second; 2: a constant first. */
	type = type_text(bits);
	format_hex(number, cut(immediate, bits));
	sprintf(name, "f%u", function_counter++);
	if (form == 0)
		sprintf(text, "func $%s global (%s v1, %s v2) -> %s {\nb0:\n  v3 = %s.%s v1, v2\n  ret v3\n}\n", name, type, type, type, op, type);
	else if (form == 1)
		sprintf(text, "func $%s global (%s v1) -> %s {\nb0:\n  v3 = %s.%s v1, %s\n  ret v3\n}\n", name, type, type, op, type, number);
	else
		sprintf(text, "func $%s global (%s v1) -> %s {\nb0:\n  v3 = %s.%s %s, v1\n  ret v3\n}\n", name, type, type, op, type, number);

	sprintf(label, "%s.%s word %u form %d imm %s", op, type, word, form, number);
	fixture_parse_text(&fx, word, text, strlen(text));
	if (fx.parsed) {
		fixture_lower(&fx, name);
		if (fx.lowered)
			check_binary_function(&fx, label, op, bits, form == 2, form == 1, cut(immediate, bits));
	}

	fixture_free(&fx);
}

/* The ops that take two integers and the widths of the integers each CPU holds in a register. */
static const char *const binary_ops[] = {
	"add", "sub", "mul", "and", "or", "xor", "sdiv", "udiv", "srem", "urem", "shl", "lshr", "ashr"
};

/* Checks every binary operation of the IR, at every width, with two registers and with a constant on each side. */
static void
test_ppc_semantic_binary(void)
{
	static const unsigned widths[] = { 8, 16, 32, 64 };
	unsigned word;
	unsigned op_number;
	unsigned width_number;
	unsigned immediate_number;
	unsigned bits;

	/* Both CPUs. */
	for (word = 4;
	     word <= 8;
	     word += 4) {
		for (op_number = 0;
		     op_number < sizeof(binary_ops) / sizeof(binary_ops[0]);
		     op_number++) {
			for (width_number = 0;
			     width_number < 4;
			     width_number++) {
				bits = widths[width_number];
				if (bits == 64 && word == 4)
					continue;

				semantic_binary(word, binary_ops[op_number], bits, 0, 0);
				for (immediate_number = 0;
				     immediate_number < IMMEDIATE_COUNT;
				     immediate_number++) {
					semantic_binary(word, binary_ops[op_number], bits, 1, immediate_values[immediate_number]);
					semantic_binary(word, binary_ops[op_number], bits, 2, immediate_values[immediate_number]);
				}
			}
		}
	}
}

/* Returns the IR name of an integer comparison condition. */
static const char *const compare_names[10] = {
	"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"
};

/* What C computes for a comparison of two values of a width, by the condition number (enum ir_cond from IR_EQ). */
static int
reference_compare(
	unsigned cond,
	unsigned bits,
	uint64_t a,
	uint64_t b)
{
	uint64_t ua;
	uint64_t ub;
	int64_t sa;
	int64_t sb;

	ua = cut(a, bits);
	ub = cut(b, bits);
	sa = signed_cut(a, bits);
	sb = signed_cut(b, bits);
	switch (cond) {
	case IR_EQ: return ua == ub;
	case IR_NE: return ua != ub;
	case IR_SLT: return sa < sb;
	case IR_SLE: return sa <= sb;
	case IR_SGT: return sa > sb;
	case IR_SGE: return sa >= sb;
	case IR_ULT: return ua < ub;
	case IR_ULE: return ua <= ub;
	case IR_UGT: return ua > ub;
	default: return ua >= ub;
	}
}

/*
 * Checks a comparison in every form: the value, the fused branch and the
 * branch that cannot be fused.  A form of 0 has two registers, 1 a constant
 * second operand, 2 a constant first; a shape of 0 returns the value, 1
 * branches on it right after (fused), 2 also reads it in a block (not fused),
 * 3 negates the value with a compare against zero.
 */
static void
semantic_compare(
	unsigned word,
	unsigned cond,
	unsigned bits,
	int form,
	int shape,
	uint64_t immediate)
{
	struct fixture fx;
	struct machine m;
	char name[32];
	char text[640];
	char number[32];
	char left[40];
	char right[40];
	char label[128];
	const char *type;
	unsigned first;
	unsigned second;
	uint64_t a;
	uint64_t b;
	uint64_t r3;
	uint64_t r4;
	unsigned long failures_before;

	type = type_text(bits);
	format_hex(number, cut(immediate, bits));
	sprintf(name, "f%u", function_counter++);
	strcpy(left, "v1");
	strcpy(right, "v2");
	if (form == 1)
		strcpy(right, number);
	else if (form == 2) {
		strcpy(left, number);
		strcpy(right, "v1");
	}

	if (shape == 0)
		sprintf(text, "func $%s global (%s v1, %s v2) -> i32 {\nb0:\n  v3 = icmp.%s.%s %s, %s\n  ret v3\n}\n", name, type, type, compare_names[cond], type, left, right);
	else if (shape == 1)
		sprintf(text, "func $%s global (%s v1, %s v2) -> i32 {\nb0:\n  v3 = icmp.%s.%s %s, %s\n  cbr v3, b1, b2\nb1:\n  ret 1\nb2:\n  ret 0\n}\n", name, type, type, compare_names[cond], type, left, right);
	else if (shape == 2)
		sprintf(text, "func $%s global (%s v1, %s v2) -> i32 {\nb0:\n  v3 = icmp.%s.%s %s, %s\n  cbr v3, b1, b2\nb1:\n  ret v3\nb2:\n  ret 7\n}\n", name, type, type, compare_names[cond], type, left, right);
	else
		sprintf(text, "func $%s global (%s v1, %s v2) -> i32 {\nb0:\n  v3 = icmp.%s.%s %s, %s\n  v4 = icmp.eq.i32 v3, 0\n  cbr v4, b1, b2\nb1:\n  ret 1\nb2:\n  ret 0\n}\n", name, type, type, compare_names[cond], type, left, right);

	sprintf(label, "icmp.%s.%s word %u form %d shape %d imm %s", compare_names[cond], type, word, form, shape, number);
	fixture_parse_text(&fx, word, text, strlen(text));
	if (fx.parsed)
		fixture_lower(&fx, name);

	if (!fx.lowered) {
		fixture_free(&fx);
		return;
	}

	/* Runs every pair of values (one value when an operand is the constant). */
	failures_before = check_failures;
	for (first = 0;
	     first < EDGE_COUNT;
	     first++) {
		for (second = 0;
		     second < EDGE_COUNT;
		     second++) {
			a = edge_values[first];
			b = edge_values[second];
			if (form != 0 && second != 0)
				continue;

			if (form == 1)
				b = immediate;

			machine_start(&m, &fx, a * 31 + b);
			if (form == 0) {
				machine_param(&m, &fx, 0, a);
				machine_param(&m, &fx, 1, b);
			} else if (form == 1) {
				machine_param(&m, &fx, 0, a);
			} else {
				machine_param(&m, &fx, 0, a);
				b = a;
				a = immediate;
			}

			if (machine_run(&m, &r3, &r4) != 0) {
				CHECK(0);
				machine_end(&m);
				break;
			}

			machine_end(&m);
			if (shape == 2 && !reference_compare(cond, bits, a, b)) {
				CHECK_U64(cut(r3, 32), 7);
			} else if (shape == 3) {
				CHECK_U64(cut(r3, 32), reference_compare(cond, bits, a, b) ? 0 : 1);
			} else {
				CHECK_U64(cut(r3, 32), reference_compare(cond, bits, a, b) ? 1 : 0);
			}

			if (check_failures != failures_before) {
				printf("  in case %s: a=%lx%08lx b=%lx%08lx\n", label, (unsigned long)(a >> 32), (unsigned long)(a & 0xffffffffU), (unsigned long)(b >> 32), (unsigned long)(b & 0xffffffffU));
				fixture_free(&fx);
				return;
			}
		}
	}

	fixture_free(&fx);
}

/* Checks every comparison condition at every width in every form and shape. */
static void
test_ppc_semantic_compare(void)
{
	static const unsigned widths[] = { 8, 16, 32, 64 };
	unsigned word;
	unsigned cond;
	unsigned width_number;
	unsigned immediate_number;
	unsigned bits;
	int shape;

	for (word = 4;
	     word <= 8;
	     word += 4) {
		for (cond = 0;
		     cond < 10;
		     cond++) {
			for (width_number = 0;
			     width_number < 4;
			     width_number++) {
				bits = widths[width_number];
				if (bits == 64 && word == 4)
					continue;

				for (shape = 0;
				     shape < 4;
				     shape++) {
					semantic_compare(word, cond, bits, 0, shape, 0);
					if (shape >= 2)
						continue;

					for (immediate_number = 0;
					     immediate_number < IMMEDIATE_COUNT;
					     immediate_number++) {
						semantic_compare(word, cond, bits, 1, shape, immediate_values[immediate_number]);
						semantic_compare(word, cond, bits, 2, shape, immediate_values[immediate_number]);
					}
				}
			}
		}
	}
}

/* Checks the unary operations, the conversions and the constants. */
static void
test_ppc_semantic_unary_and_convert(void)
{
	static const unsigned widths[] = { 8, 16, 32, 64 };
	struct fixture fx;
	struct machine m;
	char name[32];
	char text[512];
	char number[32];
	const char *to_type;
	const char *from_type;
	const char *op;
	unsigned word;
	unsigned from_bits;
	unsigned to_bits;
	unsigned from_number;
	unsigned to_number;
	unsigned op_number;
	unsigned value_number;
	uint64_t r3;
	uint64_t r4;
	uint64_t expected;
	uint64_t a;
	unsigned long failures_before;

	for (word = 4;
	     word <= 8;
	     word += 4) {
		/* Negate and not at every width. */
		for (to_number = 0;
		     to_number < 4;
		     to_number++) {
			to_bits = widths[to_number];
			if (to_bits == 64 && word == 4)
				continue;

			to_type = type_text(to_bits);
			for (op_number = 0;
			     op_number < 2;
			     op_number++) {
				op = op_number == 0 ? "neg" : "not";
				sprintf(name, "f%u", function_counter++);
				sprintf(text, "func $%s global (%s v1) -> %s {\nb0:\n  v2 = %s.%s v1\n  ret v2\n}\n", name, to_type, to_type, op, to_type);
				fixture_parse_text(&fx, word, text, strlen(text));
				if (fx.parsed)
					fixture_lower(&fx, name);

				if (fx.lowered) {
					failures_before = check_failures;
					for (value_number = 0;
					     value_number < EDGE_COUNT && check_failures == failures_before;
					     value_number++) {
						a = edge_values[value_number];
						machine_start(&m, &fx, a + 5);
						machine_param(&m, &fx, 0, a);
						if (machine_run(&m, &r3, &r4) != 0)
							CHECK(0);

						machine_end(&m);
						expected = cut(op_number == 0 ? (uint64_t)0 - a : ~a, to_bits);
						CHECK_U64(cut(r3, to_bits), expected);
					}
				}

				fixture_free(&fx);
			}
		}

		/* Sign extension, zero extension and truncation between every pair of widths. */
		for (from_number = 0;
		     from_number < 4;
		     from_number++) {
			for (to_number = 0;
			     to_number < 4;
			     to_number++) {
				from_bits = widths[from_number];
				to_bits = widths[to_number];
				if (from_bits == to_bits)
					continue;

				if ((from_bits == 64 || to_bits == 64) && word == 4)
					continue;

				from_type = type_text(from_bits);
				to_type = type_text(to_bits);
				for (op_number = 0;
				     op_number < 3;
				     op_number++) {
					if (op_number == 0 && to_bits < from_bits)
						continue;

					if (op_number == 1 && to_bits < from_bits)
						continue;

					if (op_number == 2 && to_bits > from_bits)
						continue;

					op = "sext";
					if (op_number == 1)
						op = "zext";
					else if (op_number == 2)
						op = "trunc";

					sprintf(name, "f%u", function_counter++);
					sprintf(text, "func $%s global (%s v1) -> %s {\nb0:\n  v2 = %s.%s.%s v1\n  ret v2\n}\n", name, from_type, to_type, op, to_type, from_type);
					fixture_parse_text(&fx, word, text, strlen(text));
					if (fx.parsed)
						fixture_lower(&fx, name);

					if (fx.lowered) {
						failures_before = check_failures;
						for (value_number = 0;
						     value_number < EDGE_COUNT && check_failures == failures_before;
						     value_number++) {
							a = edge_values[value_number];
							machine_start(&m, &fx, a + 9);
							machine_param(&m, &fx, 0, a);
							if (machine_run(&m, &r3, &r4) != 0)
								CHECK(0);

							machine_end(&m);
							if (op_number == 0)
								expected = cut((uint64_t)signed_cut(a, from_bits), to_bits);
							else if (op_number == 1)
								expected = cut(a, from_bits);
							else
								expected = cut(a, to_bits);

							CHECK_U64(cut(r3, to_bits), expected);
							if (check_failures != failures_before)
								printf("  in case %s.%s.%s word %u a=%lx\n", op, to_type, from_type, word, (unsigned long)a);
						}
					}

					fixture_free(&fx);
				}
			}
		}

		/* A constant and a copy of a constant at every width. */
		for (to_number = 0;
		     to_number < 4;
		     to_number++) {
			to_bits = widths[to_number];
			if (to_bits == 64 && word == 4)
				continue;

			to_type = type_text(to_bits);
			for (value_number = 0;
			     value_number < EDGE_COUNT;
			     value_number++) {
				a = edge_values[value_number];
				format_hex(number, cut(a, to_bits));
				sprintf(name, "f%u", function_counter++);
				sprintf(text, "func $%s global () -> %s {\nb0:\n  v1 = const.%s %s\n  v2 = copy.%s %s\n  v3 = xor.%s v1, v2\n  v4 = add.%s v1, v3\n  ret v4\n}\n", name, to_type, to_type, number, to_type, number, to_type, to_type);
				fixture_parse_text(&fx, word, text, strlen(text));
				if (fx.parsed)
					fixture_lower(&fx, name);

				if (fx.lowered) {
					machine_start(&m, &fx, a);
					if (machine_run(&m, &r3, &r4) != 0)
						CHECK(0);

					machine_end(&m);
					CHECK_U64(cut(r3, to_bits), cut(a, to_bits));
					if (to_bits == 64 || (to_bits == 32 && word == 4))
						CHECK_U64(r3, cut(a, to_bits));
				}

				fixture_free(&fx);
			}
		}
	}
}

/* Checks the extension of the returned value by the result type: a narrow value, and a word on the 64-bit CPU, is extended by the sign or the zero kind of the function. */
static void
test_ppc_semantic_return_extension(void)
{
	static const unsigned widths[] = { 8, 16, 32 };
	struct fixture fx;
	struct machine m;
	char name[32];
	char text[256];
	const char *type;
	unsigned word;
	unsigned width_number;
	unsigned value_number;
	unsigned bits;
	int kind;
	uint64_t r3;
	uint64_t r4;
	uint64_t a;
	uint64_t expected;

	for (word = 4;
	     word <= 8;
	     word += 4) {
		for (width_number = 0;
		     width_number < 3;
		     width_number++) {
			bits = widths[width_number];
			type = type_text(bits);
			for (kind = 0;
			     kind < 2;
			     kind++) {
				sprintf(name, "f%u", function_counter++);
				sprintf(text, "func $%s global (%s v1) -> %s {\nb0:\n  ret v1\n}\n", name, type, type);
				fixture_parse_text(&fx, word, text, strlen(text));
				if (fx.parsed) {
					((struct ir_func *)ir_symbol_at(&fx.module, ir_symbol_find(&fx.module, name))->func)->ret_ext = kind == 0 ? IR_EXT_SIGN : IR_EXT_ZERO;
					fixture_lower(&fx, name);
				}

				if (fx.lowered) {
					for (value_number = 0;
					     value_number < EDGE_COUNT;
					     value_number++) {
						a = edge_values[value_number];
						machine_start(&m, &fx, a + 3);
						machine_param(&m, &fx, 0, a);
						if (machine_run(&m, &r3, &r4) != 0)
							CHECK(0);

						machine_end(&m);
						if (kind == 0)
							expected = (uint64_t)signed_cut(a, bits);
						else
							expected = cut(a, bits);

						if (word == 4)
							expected &= 0xffffffffU;

						CHECK_U64(r3, expected);
					}
				}

				fixture_free(&fx);
			}
		}
	}
}

/* The place in the machine's memory that the accesses of a test reach: GUEST_BASE plus this. */
#define TARGET_OFFSET	0x1000U

/* Writes a signed offset as the text a memory operand takes after the register: "+12" or "-12". */
static void
format_offset(
	char *text,
	int64_t offset)
{
	if (offset < 0)
		sprintf(text, "-%lu", (unsigned long)((uint64_t)0 - (uint64_t)offset));
	else
		sprintf(text, "+%lu", (unsigned long)offset);
}

/* Checks a store and a load back through a pointer register and an offset, and the bytes in memory. */
static void
semantic_memory_offset(
	unsigned word,
	unsigned bits,
	int64_t offset,
	int through_slot)
{
	struct fixture fx;
	struct machine m;
	char name[32];
	char text[640];
	char offset_text[32];
	const char *type;
	const char *pointer_type;
	unsigned size;
	unsigned value_number;
	uint64_t r3;
	uint64_t r4;
	uint64_t value;
	uint64_t address;
	uint64_t pointer;
	unsigned long failures_before;

	type = type_text(bits);
	size = bits / 8;
	pointer_type = word == 8 ? "i64" : "i32";
	format_offset(offset_text, offset);
	sprintf(name, "f%u", function_counter++);

	/* Through a pointer parameter, or through two uses of the address of a slot (each used once, so each is folded). */
	if (!through_slot)
		sprintf(text, "func $%s global (%s v1, %s v2) -> %s {\nb0:\n  store.%s [v1%s], v2 align 1\n  v3 = load.%s [v1%s] align 1\n  ret v3\n}\n", name, pointer_type, type, type, type, offset_text, type, offset_text);
	else
		sprintf(text, "func $%s global (%s v1) -> %s {\n  slot s0 size 64 align 8 taken\nb0:\n  v2 = slotaddr s0\n  store.%s [v2%s], v1 align 1\n  v3 = slotaddr s0\n  v4 = load.%s [v3%s] align 1\n  ret v4\n}\n", name, type, type, type, offset_text, type, offset_text);

	fixture_parse_text(&fx, word, text, strlen(text));
	if (fx.parsed)
		fixture_lower(&fx, name);

	if (!fx.lowered) {
		fixture_free(&fx);
		return;
	}

	failures_before = check_failures;
	for (value_number = 0;
	     value_number < EDGE_COUNT && check_failures == failures_before;
	     value_number++) {
		value = cut(edge_values[value_number], bits);
		machine_start(&m, &fx, value + 11);

		/* The pointer is chosen so that the address of the access is in the data area. */
		address = (uint64_t)GUEST_BASE + TARGET_OFFSET;
		pointer = address - (uint64_t)offset;
		if (word == 4)
			pointer &= 0xffffffffU;

		if (!through_slot) {
			machine_param(&m, &fx, 0, pointer);
			machine_param(&m, &fx, 1, value);
		} else {
			machine_param(&m, &fx, 0, value);
			address = m.slot_address[0] + (uint64_t)offset;
		}

		if (machine_run(&m, &r3, &r4) != 0) {
			CHECK(0);
			machine_end(&m);
			break;
		}

		CHECK_U64(cut(r3, bits), value);
		CHECK_U64(guest_read(&m, address, size), value);
		machine_end(&m);
		if (check_failures != failures_before)
			printf("  in case memory word %u bits %u offset %ld slot %d value %lx\n", word, bits, (long)offset, through_slot, (unsigned long)value);
	}

	fixture_free(&fx);
}

/* Checks loads and stores of every size at displacements near the limits of the 16-bit field and of the doubleword form. */
static void
test_ppc_semantic_memory(void)
{
	static const int64_t offsets[] = {
		0, 1, 2, 3, 4, 5, 8, 12, -1, -2, -3, -4, -8, 100, 4096, 32760, 32763, 32764, 32767, 32768, 32769, 32772, 65535, 65536, 65540,
		-32764, -32768, -32769, -32772, -70000, 70000, 1000000, 0x7fffffffL, -0x7fffffffL
	};
	static const unsigned widths[] = { 8, 16, 32, 64 };
	unsigned word;
	unsigned width_number;
	unsigned offset_number;
	unsigned bits;
	int64_t offset;

	for (word = 4;
	     word <= 8;
	     word += 4) {
		for (width_number = 0;
		     width_number < 4;
		     width_number++) {
			bits = widths[width_number];
			if (bits == 64 && word == 4)
				continue;

			for (offset_number = 0;
			     offset_number < sizeof(offsets) / sizeof(offsets[0]);
			     offset_number++) {
				offset = offsets[offset_number];
				semantic_memory_offset(word, bits, offset, 0);
			}

			/* Offsets inside the slot of 64 bytes. */
			for (offset = 0;
			     offset <= 56;
			     offset += 1)
				semantic_memory_offset(word, bits, offset, 1);
		}

		/* A larger offset than 32 bits needs the doubleword CPU. */
		if (word == 8) {
			semantic_memory_offset(word, 32, Q(1, 0x10), 0);
			semantic_memory_offset(word, 64, Q(1, 0x14), 0);
			semantic_memory_offset(word, 8, -Q(1, 0x10), 0);
		}
	}
}

/* Checks a copy or a fill of a block of memory, inline and by library call, that nothing outside the block changes. */
static void
test_ppc_semantic_block(void)
{
	static const unsigned aligns[] = { 1, 2, 4, 8 };
	struct fixture fx;
	struct machine m;
	char name[32];
	char text[512];
	const char *pointer_type;
	unsigned word;
	unsigned size;
	unsigned align_number;
	unsigned align;
	unsigned number;
	unsigned kind;
	unsigned destination_offset;
	uint64_t r3;
	uint64_t r4;
	uint64_t destination;
	uint64_t source;
	unsigned long failures_before;
	unsigned char expected;

	for (word = 4;
	     word <= 8;
	     word += 4) {
		pointer_type = word == 8 ? "i64" : "i32";
		for (kind = 0;
		     kind < 4;
		     kind++) {
			for (size = 1;
			     size <= 70;
			     size++) {
				for (align_number = 0;
				     align_number < 4;
				     align_number++) {
					align = aligns[align_number];
					if (word == 4 && align == 8)
						continue;

					sprintf(name, "f%u", function_counter++);
					if (kind == 0)
						sprintf(text, "func $%s global (%s v1, %s v2) -> void {\nb0:\n  memcpy [v1], [v2] size %u align %u\n  ret\n}\n", name, pointer_type, pointer_type, size, align);
					else if (kind == 1)
						sprintf(text, "func $%s global (%s v1, i32 v2) -> void {\nb0:\n  memset [v1], v2 size %u align %u\n  ret\n}\n", name, pointer_type, size, align);
					else if (kind == 3)
						sprintf(text, "func $%s global (%s v1, %s v2) -> void {\n  slot s0 size 80 align 8 taken\nb0:\n  v3 = slotaddr s0\n  memcpy [v3], [v2] size %u align %u\n  v4 = slotaddr s0\n  memcpy [v1], [v4] size %u align %u\n  ret\n}\n", name, pointer_type, pointer_type, size, align, size, align);
					else
						sprintf(text, "func $%s global (%s v1) -> void {\nb0:\n  memset [v1], 421 size %u align %u\n  ret\n}\n", name, pointer_type, size, align);

					fixture_parse_text(&fx, word, text, strlen(text));
					if (fx.parsed)
						fixture_lower(&fx, name);

					if (!fx.lowered) {
						fixture_free(&fx);
						continue;
					}

					/* The source is a pattern, the destination a sentinel; the block starts at an address that has the alignment. */
					machine_start(&m, &fx, size * 7 + align);
					destination_offset = 0x200 + (align < 8 ? 0 : 0);
					destination = (uint64_t)GUEST_BASE + destination_offset;
					source = (uint64_t)GUEST_BASE + 0x800;
					for (number = 0;
					     number < 0x400;
					     number++) {
						m.memory[0x200 + number] = 0xaa;
						m.memory[0x800 + number] = (uint8_t)(number * 7 + 3);
					}

					if (kind == 0 || kind == 3) {
						machine_param(&m, &fx, 0, destination);
						machine_param(&m, &fx, 1, source);
					} else if (kind == 1) {
						machine_param(&m, &fx, 0, destination);
						machine_param(&m, &fx, 1, 0xc5);
					} else {
						machine_param(&m, &fx, 0, destination);
					}

					if (machine_run(&m, &r3, &r4) != 0) {
						CHECK(0);
					} else {
						failures_before = check_failures;
						for (number = 0;
						     number < size + 16;
						     number++) {
							expected = 0xaa;
							if (number < size) {
								if (kind == 0 || kind == 3)
									expected = (unsigned char)(number * 7 + 3);
								else if (kind == 1)
									expected = 0xc5;
								else
									expected = 0xa5;
							}

							CHECK_U64(m.memory[0x200 + number], expected);
						}

						if (check_failures != failures_before)
							printf("  in case block kind %u word %u size %u align %u\n", kind, word, size, align);
					}

					machine_end(&m);
					fixture_free(&fx);
				}
			}
		}
	}
}

/* Builds the text of a switch function: n cases with the given values, case i returning 100 + i, the default 99. */
static void
switch_text(
	char *text,
	const char *name,
	unsigned bits,
	const uint64_t *values,
	unsigned count)
{
	char number[32];
	unsigned index;
	size_t length;

	sprintf(text, "func $%s global (%s v1) -> i32 {\nb0:\n  switch.%s v1 [", name, type_text(bits), type_text(bits));
	for (index = 0;
	     index < count;
	     index++) {
		format_hex(number, cut(values[index], bits));
		length = strlen(text);
		sprintf(text + length, "%s%s: b%u", index == 0 ? "" : ", ", number, index + 1);
	}

	length = strlen(text);
	sprintf(text + length, "] default b%u\n", count + 1);
	for (index = 0;
	     index < count;
	     index++) {
		length = strlen(text);
		sprintf(text + length, "b%u:\n  ret %u\n", index + 1, 100 + index);
	}

	length = strlen(text);
	sprintf(text + length, "b%u:\n  ret 99\n}\n", count + 1);
}

/* Checks switches that are jump tables and switches that are chains, at every width. */
static void
test_ppc_semantic_switch(void)
{
	static const uint64_t dense[] = { 0, 1, 2, 3, 4, 5 };
	static const uint64_t shifted[] = { 10, 11, 12, 14, 15, 17 };
	static const uint64_t high[] = { 250, 251, 252, 253, 255 };
	static const uint64_t sparse[] = { 1, 100, 200, 250 };
	static const uint64_t few[] = { 3, 4, 5 };
	static const uint64_t wide[] = { 7, 1000, 0x7fff, 0x8000, 0xffff, 0x12345, 0x7fffffffU, 0x80000000U, 0xffffffffU };
	static const uint64_t negative[] = { 0, 1, 2, 0xfffffffdU, 0xfffffffeU, 0xffffffffU };
	static const uint64_t big[] = { Q(1, 0), Q(1, 1), Q(1, 2), Q(1, 3), Q(1, 5) };
	static const uint64_t table_of_one[] = { 9 };
	static const uint64_t from_one[] = { 1, 2, 3, 4, 6 };
	static const uint64_t edge_table[] = { 0, 4, 8, 11 };
	static const uint64_t edge_chain[] = { 0, 4, 8, 13 };
	static const uint64_t three_dense[] = { 1, 2, 3 };
	struct sets {
		const uint64_t *values;
		unsigned count;
		unsigned min_bits;
		unsigned tables;
	};
	static const struct sets all_sets[] = {
		{ dense, 6, 8, 1 }, { shifted, 6, 8, 1 }, { high, 5, 8, 1 }, { sparse, 4, 8, 0 }, { few, 3, 8, 0 },
		{ wide, 9, 32, 0 }, { negative, 6, 32, 0 }, { big, 5, 64, 1 }, { table_of_one, 1, 8, 0 },
		{ from_one, 5, 8, 1 }, { edge_table, 4, 8, 1 }, { edge_chain, 4, 8, 0 }, { three_dense, 3, 8, 0 }
	};
	static const unsigned widths[] = { 8, 16, 32, 64 };
	struct fixture fx;
	struct machine m;
	char name[32];
	char text[2048];
	unsigned word;
	unsigned set_number;
	unsigned width_number;
	unsigned bits;
	unsigned index;
	unsigned probe;
	uint64_t r3;
	uint64_t r4;
	uint64_t value;
	uint64_t expected;
	unsigned long failures_before;
	uint64_t probes[64];
	unsigned probe_count;

	for (word = 4;
	     word <= 8;
	     word += 4) {
		for (set_number = 0;
		     set_number < sizeof(all_sets) / sizeof(all_sets[0]);
		     set_number++) {
			for (width_number = 0;
			     width_number < 4;
			     width_number++) {
				bits = widths[width_number];
				if (bits == 64 && word == 4)
					continue;

				if (bits < all_sets[set_number].min_bits)
					continue;

				if (all_sets[set_number].min_bits == 64 && bits != 64)
					continue;

				sprintf(name, "f%u", function_counter++);
				switch_text(text, name, bits, all_sets[set_number].values, all_sets[set_number].count);
				fixture_parse_text(&fx, word, text, strlen(text));
				if (fx.parsed)
					fixture_lower(&fx, name);

				if (!fx.lowered) {
					fixture_free(&fx);
					continue;
				}

				/* A switch of enough cases close together is a table, any other a chain. */
				CHECK_U64(count_opcode(&fx.out, PPC_JMP_TABLE), all_sets[set_number].tables);

				/* The probes: every case value and its neighbours, and a few far values. */
				probe_count = 0;
				for (index = 0;
				     index < all_sets[set_number].count && probe_count + 3 < 60;
				     index++) {
					probes[probe_count++] = cut(all_sets[set_number].values[index], bits);
					probes[probe_count++] = cut(all_sets[set_number].values[index] + 1, bits);
					probes[probe_count++] = cut(all_sets[set_number].values[index] - 1, bits);
				}

				probes[probe_count++] = 0;
				probes[probe_count++] = cut(Q(0xffffffffU, 0xffffffffU), bits);
				probes[probe_count++] = cut(Q(0x80000000U, 0), bits);

				failures_before = check_failures;
				for (probe = 0;
				     probe < probe_count && check_failures == failures_before;
				     probe++) {
					value = probes[probe];
					expected = 99;
					for (index = 0;
					     index < all_sets[set_number].count;
					     index++) {
						if (cut(all_sets[set_number].values[index], bits) == value)
							expected = 100 + index;
					}

					machine_start(&m, &fx, value + 1);
					machine_param(&m, &fx, 0, value);
					if (machine_run(&m, &r3, &r4) != 0)
						CHECK(0);

					machine_end(&m);
					CHECK_U64(cut(r3, 32), expected);
					if (check_failures != failures_before)
						printf("  in case switch set %u bits %u word %u value %lx\n", set_number, bits, word, (unsigned long)value);
				}

				fixture_free(&fx);
			}
		}
	}
}

/* Lowers a function of IR text and compares its machine text with the expected lines. */
static void
expect_function(
	const char *case_name,
	unsigned word,
	const char *const *ir_lines,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	/* Lowers the function f. */
	fixture_parse(&fx, word, ir_lines);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.out);
		zc_buf_init(&expected);
		join_lines(&expected, expected_lines);
		zc_buf_putc(&expected, 0);
		compare_text(case_name, (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);
	}

	fixture_free(&fx);
}

/* Checks the sums and differences with constants of the sizes the immediate forms have. */
static void
test_ppc_text_add_sub(void)
{
	static const char *const ir64[] = {
		"func $f global (i32 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = add.i32 v1, 5",
		"  v4 = add.i32 v1, 40000",
		"  v5 = add.i64 v2, -70000",
		"  v6 = add.i32 7, v1",
		"  v7 = add.i64 v2, 0x80000000",
		"  v8 = sub.i32 v1, 5",
		"  v9 = sub.i32 100000, v1",
		"  v10 = sub.i32 9, v1",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: ADDI v2.4, v0.4, $5",
		"1: ADDIS v10.4, v0.4, $1",
		"1: ADDI v3.4, v10.4, $-25536",
		"1: ADDIS v11.8, v1.8, $-1",
		"1: ADDI v4.8, v11.8, $-4464",
		"1: ADDI v5.4, v0.4, $7",
		"1: LIS v12.8, $-32768",
		"1: RLDICL v12.8, v12.8, $0, $32",
		"1: ADD v6.8, v1.8, v12.8",
		"1: ADDI v7.4, v0.4, $-5",
		"1: LIS v13.4, $1",
		"1: ORI v13.4, v13.4, $34464",
		"1: SUBF v8.4, v0.4, v13.4",
		"1: SUBFIC v9.4, v0.4, $9",
		"1: MR %r3.8, v4.8",
		"1: BLR mask=1",
		NULL
	};
	static const char *const ir32[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = add.i32 v1, 5",
		"  v4 = add.i32 v1, 0x7fffffff",
		"  v5 = sub.i32 100000, v1",
		"  v6 = add.i32 v2, 0xffff0000",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected32[] = {
		"1: ADDI v2.4, v0.4, $5",
		"1: ADDIS v6.4, v0.4, $-32768",
		"1: ADDI v3.4, v6.4, $-1",
		"1: LIS v7.4, $1",
		"1: ORI v7.4, v7.4, $34464",
		"1: SUBF v4.4, v0.4, v7.4",
		"1: ADDIS v5.4, v1.4, $-1",
		"1: MR %r3.4, v3.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function("add_sub word 8", 8, ir64, expected64);
	expect_function("add_sub word 4", 4, ir32, expected32);
}

/* Checks the constants: one instruction to five. */
static void
test_ppc_text_constants(void)
{
	static const char *const ir64[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.i64 0",
		"  v2 = const.i64 -1",
		"  v3 = const.i64 0x8000",
		"  v4 = const.i64 0x12345678",
		"  v5 = const.i64 0xffffffff",
		"  v6 = const.i64 0x123456789abcdef0",
		"  v7 = const.i64 0xffffffff00000000",
		"  v8 = const.i32 0x80000000",
		"  v9 = const.i64 0x0001000000000001",
		"  v10 = const.i64 0x100000000",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: LI v0.8, $0",
		"1: LI v1.8, $-1",
		"1: LIS v2.8, $0",
		"1: ORI v2.8, v2.8, $32768",
		"1: LIS v3.8, $4660",
		"1: ORI v3.8, v3.8, $22136",
		"1: LIS v4.8, $-1",
		"1: ORI v4.8, v4.8, $65535",
		"1: RLDICL v4.8, v4.8, $0, $32",
		"1: LIS v5.8, $4660",
		"1: ORI v5.8, v5.8, $22136",
		"1: RLDICR v5.8, v5.8, $32, $31",
		"1: ORIS v5.8, v5.8, $39612",
		"1: ORI v5.8, v5.8, $57072",
		"1: LI v6.8, $-1",
		"1: RLDICR v6.8, v6.8, $32, $31",
		"1: LIS v7.4, $-32768",
		"1: LIS v8.8, $1",
		"1: RLDICR v8.8, v8.8, $32, $31",
		"1: ORI v8.8, v8.8, $1",
		"1: LI v9.8, $1",
		"1: RLDICR v9.8, v9.8, $32, $31",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir32[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.i32 0",
		"  v2 = const.i32 0xffff8000",
		"  v3 = const.i32 0x12345678",
		"  v4 = const.i32 0x10000",
		"  v5 = const.i8 200",
		"  v6 = const.i16 0x8000",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected32[] = {
		"1: LI v0.4, $0",
		"1: LI v1.4, $-32768",
		"1: LIS v2.4, $4660",
		"1: ORI v2.4, v2.4, $22136",
		"1: LIS v3.4, $1",
		"1: LI v4.4, $-56",
		"1: LI v5.4, $-32768",
		"1: BLR mask=0",
		NULL
	};

	expect_function("constants word 8", 8, ir64, expected64);
	expect_function("constants word 4", 4, ir32, expected32);
}

/* Checks the logical operations with constants: the masks of one run of ones are rotates, the halves of an or. */
static void
test_ppc_text_logic(void)
{
	static const char *const ir64[] = {
		"func $f global (i64 v1, i32 v2) -> void {",
		"b0:",
		"  v3 = and.i64 v1, 255",
		"  v4 = and.i64 v1, 0xffffffff",
		"  v5 = and.i64 v1, 0xfffffffffffffff0",
		"  v6 = and.i32 v2, 0xff00",
		"  v7 = and.i32 v2, 0xf000000f",
		"  v8 = and.i32 v2, 0x5555",
		"  v9 = or.i32 v2, 0x12345",
		"  v10 = xor.i64 v1, 0x10000",
		"  v11 = or.i64 v1, 0x100000000",
		"  v12 = and.i64 v1, 0x12345",
		"  v13 = and.i32 0xff, v2",
		"  v14 = or.i32 v2, 0",
		"  v15 = and.i32 v2, 0xffffffff",
		"  v16 = not.i64 v1",
		"  v17 = neg.i32 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: RLDICL v2.8, v0.8, $0, $56",
		"1: RLDICL v3.8, v0.8, $0, $32",
		"1: RLDICR v4.8, v0.8, $0, $59",
		"1: RLWINM v5.4, v1.4, $0, mb=16 me=23",
		"1: RLWINM v6.4, v1.4, $0, mb=28 me=3",
		"1: ANDI_DOT v7.4, v1.4, $21845",
		"1: ORIS v17.4, v1.4, $1",
		"1: ORI v8.4, v17.4, $9029",
		"1: XORIS v9.8, v0.8, $1",
		"1: LI v18.8, $1",
		"1: RLDICR v18.8, v18.8, $32, $31",
		"1: OR v10.8, v0.8, v18.8",
		"1: LIS v19.8, $1",
		"1: ORI v19.8, v19.8, $9029",
		"1: AND v11.8, v0.8, v19.8",
		"1: RLWINM v12.4, v1.4, $0, mb=24 me=31",
		"1: MR v13.4, v1.4",
		"1: MR v14.4, v1.4",
		"1: NOR v15.8, v0.8, v0.8",
		"1: NEG v16.4, v1.4",
		"1: BLR mask=0",
		NULL
	};

	expect_function("logic word 8", 8, ir64, expected64);
}

/* Checks the shifts: constant counts are rotates and algebraic shifts, variable counts the shift instructions, narrow values are extended first. */
static void
test_ppc_text_shifts(void)
{
	static const char *const ir64[] = {
		"func $f global (i32 v1, i64 v2, i8 v3, i8 v4, i32 v5) -> void {",
		"b0:",
		"  v6 = shl.i32 v1, 3",
		"  v7 = lshr.i32 v1, 3",
		"  v8 = ashr.i32 v1, 3",
		"  v9 = shl.i64 v2, 3",
		"  v10 = lshr.i64 v2, 3",
		"  v11 = ashr.i64 v2, 3",
		"  v12 = shl.i32 v1, v5",
		"  v13 = lshr.i8 v3, 2",
		"  v14 = ashr.i8 v3, v4",
		"  v15 = shl.i32 v1, 40",
		"  v16 = lshr.i32 v1, 0",
		"  v17 = ashr.i64 v2, 70",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: RLWINM v5.4, v0.4, $3, mb=0 me=28",
		"1: RLWINM v6.4, v0.4, $29, mb=3 me=31",
		"1: SRAI v7.4, v0.4, $3",
		"1: RLDICR v8.8, v1.8, $3, $60",
		"1: RLDICL v9.8, v1.8, $61, $3",
		"1: SRAI v10.8, v1.8, $3",
		"1: SL v11.4, v0.4, v4.4",
		"1: RLWINM v17.4, v2.4, $0, mb=24 me=31",
		"1: RLWINM v12.4, v17.4, $30, mb=2 me=31",
		"1: EXTSB v18.4, v2.4",
		"1: SRA v13.4, v18.4, v3.4",
		"1: LI v14.4, $0",
		"1: MR v15.4, v0.4",
		"1: SRAI v16.8, v1.8, $63",
		"1: BLR mask=0",
		NULL
	};

	expect_function("shifts word 8", 8, ir64, expected64);
}

/* Checks the multiplies, divisions and remainders. */
static void
test_ppc_text_mul_div(void)
{
	static const char *const ir64[] = {
		"func $f global (i32 v1, i32 v2, i64 v3, i64 v4, i8 v5) -> void {",
		"b0:",
		"  v6 = mul.i32 v1, v2",
		"  v7 = mul.i32 v1, 7",
		"  v8 = mul.i32 40000, v1",
		"  v9 = sdiv.i32 v1, v2",
		"  v10 = udiv.i64 v3, v4",
		"  v11 = srem.i32 v1, v2",
		"  v12 = urem.i64 v3, v4",
		"  v13 = sdiv.i8 v5, v5",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: MULL v5.4, v0.4, v1.4",
		"1: MULLI v6.4, v0.4, $7",
		"1: LIS v13.4, $0",
		"1: ORI v13.4, v13.4, $40000",
		"1: MULL v7.4, v0.4, v13.4",
		"1: DIVS v8.4, v0.4, v1.4",
		"1: DIVU v9.8, v2.8, v3.8",
		"1: DIVS v14.4, v0.4, v1.4",
		"1: MULL v15.4, v14.4, v1.4",
		"1: SUBF v10.4, v15.4, v0.4",
		"1: DIVU v16.8, v2.8, v3.8",
		"1: MULL v17.8, v16.8, v3.8",
		"1: SUBF v11.8, v17.8, v2.8",
		"1: EXTSB v18.4, v4.4",
		"1: EXTSB v19.4, v4.4",
		"1: DIVS v12.4, v18.4, v19.4",
		"1: BLR mask=0",
		NULL
	};

	expect_function("mul_div word 8", 8, ir64, expected64);
}

/* Checks the comparisons that make a value. */
static void
test_ppc_text_compare(void)
{
	static const char *const ir64[] = {
		"func $f global (i32 v1, i32 v2, i64 v3, i8 v4, i16 v5) -> i32 {",
		"b0:",
		"  v6 = icmp.slt.i32 v1, v2",
		"  v7 = icmp.ult.i64 v3, 100",
		"  v8 = icmp.eq.i32 v1, 0x12345",
		"  v9 = icmp.sgt.i32 5, v1",
		"  v10 = icmp.ugt.i8 v4, 200",
		"  v11 = icmp.sle.i16 v5, v5",
		"  v12 = icmp.ne.i64 v3, v3",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: CMP v0.4, v1.4",
		"1: SETCC v5.4, cr0.lt",
		"1: CMPLI v2.8, $100",
		"1: SETCC v6.4, cr0.lt",
		"1: LIS v12.4, $1",
		"1: ORI v12.4, v12.4, $9029",
		"1: CMPL v0.4, v12.4",
		"1: SETCC v7.4, cr0.eq",
		"1: CMPI v0.4, $5",
		"1: SETCC v8.4, cr0.lt",
		"1: RLWINM v13.4, v3.4, $0, mb=24 me=31",
		"1: CMPLI v13.4, $200",
		"1: SETCC v9.4, cr0.gt",
		"1: EXTSH v14.4, v4.4",
		"1: EXTSH v15.4, v4.4",
		"1: CMP v14.4, v15.4",
		"1: SETCC v10.4, cr0.le",
		"1: CMPL v2.8, v2.8",
		"1: SETCC v11.4, cr0.ne",
		"1: EXTSW %r3.8, v5.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function("compare word 8", 8, ir64, expected64);
}

/* Checks the conversions and the return of a narrow value. */
static void
test_ppc_text_convert(void)
{
	static const char *const ir64[] = {
		"func $f global (i8 v1, i16 v2, i32 v3) -> i8 {",
		"b0:",
		"  v4 = sext.i32.i8 v1",
		"  v5 = zext.i32.i16 v2",
		"  v6 = sext.i64.i32 v3",
		"  v7 = zext.i64.i32 v3",
		"  v8 = trunc.i8.i32 v3",
		"  v9 = sext.i64.i16 v2",
		"  v10 = zext.i64.i8 v1",
		"  ret v8",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: EXTSB v3.4, v0.4",
		"1: RLWINM v4.4, v1.4, $0, mb=16 me=31",
		"1: EXTSW v5.8, v2.4",
		"1: RLDICL v6.8, v2.4, $0, $32",
		"1: MR v7.4, v2.4",
		"1: EXTSH v8.8, v1.4",
		"1: RLWINM v9.4, v0.4, $0, mb=24 me=31",
		"1: EXTSB %r3.4, v7.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function("convert word 8", 8, ir64, expected64);
}

/* Checks the loads and stores: the displacement forms, the doubleword rule, frame slots. */
static void
test_ppc_text_memory(void)
{
	static const char *const ir64[] = {
		"func $f global (i64 v1, i32 v2, i8 v3) -> i64 {",
		"  slot s0 size 32 align 8 taken",
		"  slot s1 size 16 align 1 taken",
		"b0:",
		"  v4 = load.i64 [v1+8] align 8",
		"  v5 = load.i64 [v1+6] align 1",
		"  v6 = load.i32 [v1+40000] align 4",
		"  v7 = load.i8 [v1-4] align 1",
		"  store.i64 [v1+16], v4 align 8",
		"  store.i16 [v1+2], 7 align 2",
		"  v8 = slotaddr s0",
		"  v9 = load.i64 [v8+8] align 8",
		"  v10 = slotaddr s1",
		"  store.i64 [v10+8], v9 align 1",
		"  v11 = slotaddr s0",
		"  v12 = load.i32 [v11+40000] align 4",
		"  v13 = slotaddr s0",
		"  v14 = add.i64 v13, 1",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: LOAD v3.8, [v0+8].8",
		"1: ADDI v14.8, v0.8, $6",
		"1: LOAD v4.8, [v14+0].8",
		"1: ADDIS v16.8, v0.8, $1",
		"1: ADDI v15.8, v16.8, $-25536",
		"1: LOAD v5.4, [v15+0].4",
		"1: LOAD v6.4, [v0-4].1",
		"1: STORE [v0+16].8, v3.8",
		"1: LI v17.4, $7",
		"1: STORE [v0+2].2, v17.4",
		"1: LOAD v8.8, [s0+8].8",
		"1: ADDI v18.8, [s1+8].8",
		"1: STORE [v18+0].8, v8.8",
		"1: ADDI v19.8, [s0+40000].8",
		"1: LOAD v11.4, [v19+0].4",
		"1: ADDI v12.8, [s0+0].8",
		"1: ADDI v13.8, v12.8, $1",
		"1: MR %r3.8, v3.8",
		"1: BLR mask=1",
		NULL
	};
	static const char *const ir32[] = {
		"func $f global (i32 v1, i8 v2) -> i32 {",
		"  slot s0 size 16 align 4 taken",
		"b0:",
		"  v3 = load.i32 [v1+8] align 4",
		"  v4 = load.i16 [v1+2] align 2",
		"  v5 = load.i32 [v1-40000] align 4",
		"  store.i8 [v1+1], v2 align 1",
		"  v6 = slotaddr s0",
		"  store.i32 [v6+4], v3 align 4",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected32[] = {
		"1: LOAD v2.4, [v0+8].4",
		"1: LOAD v3.4, [v0+2].2",
		"1: ADDIS v7.4, v0.4, $-1",
		"1: ADDI v6.4, v7.4, $25536",
		"1: LOAD v4.4, [v6+0].4",
		"1: STORE [v0+1].1, v1.4",
		"1: STORE [s0+4].4, v2.4",
		"1: MR %r3.4, v2.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function("memory word 8", 8, ir64, expected64);
	expect_function("memory word 4", 4, ir32, expected32);
}

/* Checks a floating load, store and return (the floating arithmetic is not the core's here). */
static void
test_ppc_text_float_access(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, f32 v2, f64 v3) -> f64 {",
		"b0:",
		"  store.f32 [v1+4], v2 align 4",
		"  store.f64 [v1+8], v3 align 8",
		"  v4 = load.f32 [v1+4] align 4",
		"  v5 = load.f64 [v1+8] align 8",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"1: STFS [v0+4].4, v1.4",
		"1: STFD [v0+8].8, v2.8",
		"1: LFS v3.4, [v0+4].4",
		"1: LFD v4.8, [v0+8].8",
		"1: FMR %f1.8, v4.8",
		"1: BLR mask=4",
		NULL
	};
	static const char *const ir64[] = {
		"func $f global (i64 v1, f32 v2, f64 v3) -> f64 {",
		"b0:",
		"  store.f32 [v1+4], v2 align 4",
		"  store.f64 [v1+8], v3 align 8",
		"  v4 = load.f32 [v1+4] align 4",
		"  v5 = load.f64 [v1+8] align 8",
		"  ret v5",
		"}",
		NULL
	};

	expect_function("float access word 4", 4, ir, expected);
	expect_function("float access word 8", 8, ir64, expected);
}

/* Checks that a float or a double below the alignment of a word goes in words through a slot, and one of 4-byte alignment does not. */
static void
test_ppc_text_float_unaligned(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, f32 v2, f64 v3) -> f64 {",
		"b0:",
		"  store.f32 [v1+1], v2 align 1",
		"  store.f64 [v1+2], v3 align 2",
		"  v4 = load.f32 [v1+1] align 1",
		"  v5 = load.f64 [v1+6] align 2",
		"  v6 = load.f64 [v1+8] align 4",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"1: STFS [s0+0].4, v1.4",
		"1: LOAD v6.4, [s0+0].4",
		"1: STORE [v0+1].4, v6.4",
		"1: STFD [s1+0].8, v2.8",
		"1: LOAD v7.4, [s1+0].4",
		"1: STORE [v0+2].4, v7.4",
		"1: LOAD v8.4, [s1+4].4",
		"1: STORE [v0+6].4, v8.4",
		"1: LOAD v9.4, [v0+1].4",
		"1: STORE [s2+0].4, v9.4",
		"1: LFS v3.4, [s2+0].4",
		"1: LOAD v10.4, [v0+6].4",
		"1: STORE [s3+0].4, v10.4",
		"1: LOAD v11.4, [v0+10].4",
		"1: STORE [s3+4].4, v11.4",
		"1: LFD v4.8, [s3+0].8",
		"1: LFD v5.8, [v0+8].8",
		"1: FMR %f1.8, v5.8",
		"1: BLR mask=4",
		NULL
	};
	static const char *const ir64[] = {
		"func $f global (i64 v1, f32 v2, f64 v3) -> f64 {",
		"b0:",
		"  store.f32 [v1+1], v2 align 1",
		"  store.f64 [v1+2], v3 align 2",
		"  v4 = load.f32 [v1+1] align 1",
		"  v5 = load.f64 [v1+6] align 2",
		"  v6 = load.f64 [v1+8] align 4",
		"  ret v6",
		"}",
		NULL
	};

	expect_function("float unaligned word 4", 4, ir, expected);
	expect_function("float unaligned word 8", 8, ir64, expected);
}

/* Checks branches: a fused compare, a value compared with zero, constant and unconditional jumps. */
static void
test_ppc_text_branches(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2, i32 v3) -> i32 {",
		"b0:",
		"  v4 = icmp.slt.i32 v1, v2",
		"  cbr v4, b1, b2",
		"b1:",
		"  cbr v1, b2, b3",
		"b2:",
		"  cbr 1, b3, b1",
		"b3:",
		"  br b4",
		"b4:",
		"  unreachable",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"1: CMP v0.4, v1.4",
		"1: BC cr0.lt, b2",
		"1: B b3",
		"2: CMPI v0.4, $0",
		"2: BC cr0.ne, b3",
		"2: B b4",
		"3: B b4",
		"4: B b5",
		"5: B b5",
		NULL
	};

	expect_function("branches word 4", 4, ir, expected);
	expect_function("branches word 8", 8, ir, expected);
}

/* Checks a switch that is a jump table and one that is a chain of compares. */
static void
test_ppc_text_switch(void)
{
	static const char *const table_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [10: b1, 11: b2, 12: b3, 14: b4] default b5",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"b4:",
		"  ret 4",
		"b5:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const table_expected[] = {
		"1: ADDI v1.4, v0.4, $-10",
		"1: RLDICL v2.8, v1.8, $0, $32",
		"1: CMPLI v2.8, $4",
		"1: BC cr0.gt, b6",
		"1: B b7",
		"2: LI v3.4, $1",
		"2: EXTSW %r3.8, v3.4",
		"2: BLR mask=1",
		"3: LI v4.4, $2",
		"3: EXTSW %r3.8, v4.4",
		"3: BLR mask=1",
		"4: LI v5.4, $3",
		"4: EXTSW %r3.8, v5.4",
		"4: BLR mask=1",
		"5: LI v6.4, $4",
		"5: EXTSW %r3.8, v6.4",
		"5: BLR mask=1",
		"6: LI v7.4, $0",
		"6: EXTSW %r3.8, v7.4",
		"6: BLR mask=1",
		"7: JMP_TABLE v2.8, $0",
		"7: JT_TARGET b2",
		"7: JT_TARGET b3",
		"7: JT_TARGET b4",
		"7: JT_TARGET b6",
		"7: JT_TARGET b5",
		NULL
	};
	static const char *const table_expected_word4[] = {
		"1: ADDI v1.4, v0.4, $-10",
		"1: CMPLI v1.4, $4",
		"1: BC cr0.gt, b6",
		"1: B b7",
		"2: LI v2.4, $1",
		"2: MR %r3.4, v2.4",
		"2: BLR mask=1",
		"3: LI v3.4, $2",
		"3: MR %r3.4, v3.4",
		"3: BLR mask=1",
		"4: LI v4.4, $3",
		"4: MR %r3.4, v4.4",
		"4: BLR mask=1",
		"5: LI v5.4, $4",
		"5: MR %r3.4, v5.4",
		"5: BLR mask=1",
		"6: LI v6.4, $0",
		"6: MR %r3.4, v6.4",
		"6: BLR mask=1",
		"7: JMP_TABLE v1.4, $0",
		"7: JT_TARGET b2",
		"7: JT_TARGET b3",
		"7: JT_TARGET b4",
		"7: JT_TARGET b6",
		"7: JT_TARGET b5",
		NULL
	};
	static const char *const chain_ir[] = {
		"func $f global (i8 v1) -> i32 {",
		"b0:",
		"  switch.i8 v1 [1: b1, 100: b2, 200: b3] default b4",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"b4:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const chain_expected[] = {
		"1: RLWINM v1.4, v0.4, $0, mb=24 me=31",
		"1: CMPLI v1.4, $1",
		"1: BC cr0.eq, b2",
		"1: B b6",
		"2: LI v2.4, $1",
		"2: MR %r3.4, v2.4",
		"2: BLR mask=1",
		"3: LI v3.4, $2",
		"3: MR %r3.4, v3.4",
		"3: BLR mask=1",
		"4: LI v4.4, $3",
		"4: MR %r3.4, v4.4",
		"4: BLR mask=1",
		"5: LI v5.4, $0",
		"5: MR %r3.4, v5.4",
		"5: BLR mask=1",
		"6: CMPLI v1.4, $100",
		"6: BC cr0.eq, b3",
		"6: B b7",
		"7: CMPLI v1.4, $200",
		"7: BC cr0.eq, b4",
		"7: B b5",
		NULL
	};

	expect_function("switch table word 8", 8, table_ir, table_expected);
	expect_function("switch table word 4", 4, table_ir, table_expected_word4);
	expect_function("switch chain word 4", 4, chain_ir, chain_expected);
}

/* Checks the copy and the fill of blocks of memory: pieces by alignment, calls of the library. */
static void
test_ppc_text_block(void)
{
	static const char *const ir64[] = {
		"func $f global (i64 v1, i64 v2, i32 v3) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 12 align 4",
		"  memcpy [v1], [v2] size 16 align 8",
		"  memset [v1], v3 size 7 align 1",
		"  memset [v1], 0 size 8 align 8",
		"  memcpy [v1], [v2] size 100 align 8",
		"  memset [v1], 7 size 40 align 1",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: LOAD v3.4, [v1+0].4",
		"1: STORE [v0+0].4, v3.4",
		"1: LOAD v4.4, [v1+4].4",
		"1: STORE [v0+4].4, v4.4",
		"1: LOAD v5.4, [v1+8].4",
		"1: STORE [v0+8].4, v5.4",
		"1: LOAD v6.8, [v1+0].8",
		"1: STORE [v0+0].8, v6.8",
		"1: LOAD v7.8, [v1+8].8",
		"1: STORE [v0+8].8, v7.8",
		"1: STORE [v0+0].1, v2.4",
		"1: STORE [v0+1].1, v2.4",
		"1: STORE [v0+2].1, v2.4",
		"1: STORE [v0+3].1, v2.4",
		"1: STORE [v0+4].1, v2.4",
		"1: STORE [v0+5].1, v2.4",
		"1: STORE [v0+6].1, v2.4",
		"1: LI v8.8, $0",
		"1: STORE [v0+0].8, v8.8",
		"1: MR %r3.8, v0.8",
		"1: MR %r4.8, v1.8",
		"1: LI %r5.8, $100",
		"1: BL $memcpy call, {gpr=3 fpr=0}",
		"1: NOP_AFTER_CALL",
		"1: LI v9.4, $7",
		"1: MR %r3.8, v0.8",
		"1: MR %r4.8, v9.8",
		"1: LI %r5.8, $40",
		"1: BL $memset call, {gpr=3 fpr=0}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir32[] = {
		"func $f global (i32 v1, i32 v2) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 8 align 8",
		"  memcpy [v1], [v2] size 6 align 2",
		"  memcpy [v1], [v2] size 40 align 4",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected32[] = {
		"1: LOAD v2.4, [v1+0].4",
		"1: STORE [v0+0].4, v2.4",
		"1: LOAD v3.4, [v1+4].4",
		"1: STORE [v0+4].4, v3.4",
		"1: LOAD v4.4, [v1+0].2",
		"1: STORE [v0+0].2, v4.4",
		"1: LOAD v5.4, [v1+2].2",
		"1: STORE [v0+2].2, v5.4",
		"1: LOAD v6.4, [v1+4].2",
		"1: STORE [v0+4].2, v6.4",
		"1: MR %r3.4, v0.4",
		"1: MR %r4.4, v1.4",
		"1: LI %r5.4, $40",
		"1: BL $memcpy call, {gpr=3 fpr=0}",
		"1: BLR mask=0",
		NULL
	};

	expect_function("block word 8", 8, ir64, expected64);
	expect_function("block word 4", 4, ir32, expected32);
}

/* Counts the instructions of an opcode in a machine function. */
static unsigned
count_opcode(
	const struct cg_func *func,
	uint32_t opcode)
{
	const struct cg_block *block;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned count;

	count = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			if (cg_inst_at(block, inst_number)->opcode == opcode)
				count++;
		}
	}

	/* Succeeded: the count. */
	return count;
}

/* Checks the choices between an immediate form and a register at the edges of the immediate fields, and the shifts at the width. */
static void
test_ppc_text_edges(void)
{
	static const char *const ir64[] = {
		"func $f global (i32 v1, i64 v2, i8 v3) -> void {",
		"b0:",
		"  v4 = add.i32 v1, 0",
		"  v5 = add.i32 v1, -32768",
		"  v6 = add.i64 v2, 0x7fff0000",
		"  v7 = sub.i32 32768, v1",
		"  v8 = sub.i32 32767, v1",
		"  v9 = mul.i32 v1, 32768",
		"  v10 = mul.i32 v1, 32767",
		"  v11 = or.i32 v1, 0xffffffff",
		"  v12 = and.i32 v1, 0xaaaa",
		"  v13 = shl.i32 v1, 32",
		"  v14 = icmp.slt.i32 v1, 32768",
		"  v15 = icmp.slt.i32 v1, 32767",
		"  v16 = icmp.ult.i32 v1, 0x10000",
		"  v17 = icmp.ult.i32 v1, 0xffff",
		"  v18 = icmp.eq.i32 v1, 0xffff",
		"  v19 = icmp.eq.i32 v1, 0x8000",
		"  v20 = const.i64 0x7fffffff",
		"  v21 = copy.i8 200",
		"  v22 = shl.i64 v2, 64",
		"  v23 = sub.i32 v1, 0",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: MR v3.4, v0.4",
		"1: ADDI v4.4, v0.4, $-32768",
		"1: ADDIS v5.8, v1.8, $32767",
		"1: LIS v23.4, $0",
		"1: ORI v23.4, v23.4, $32768",
		"1: SUBF v6.4, v0.4, v23.4",
		"1: SUBFIC v7.4, v0.4, $32767",
		"1: LIS v24.4, $0",
		"1: ORI v24.4, v24.4, $32768",
		"1: MULL v8.4, v0.4, v24.4",
		"1: MULLI v9.4, v0.4, $32767",
		"1: ORIS v25.4, v0.4, $65535",
		"1: ORI v10.4, v25.4, $65535",
		"1: ANDI_DOT v11.4, v0.4, $43690",
		"1: LI v12.4, $0",
		"1: LIS v26.4, $0",
		"1: ORI v26.4, v26.4, $32768",
		"1: CMP v0.4, v26.4",
		"1: SETCC v13.4, cr0.lt",
		"1: CMPI v0.4, $32767",
		"1: SETCC v14.4, cr0.lt",
		"1: LIS v27.4, $1",
		"1: CMPL v0.4, v27.4",
		"1: SETCC v15.4, cr0.lt",
		"1: CMPLI v0.4, $65535",
		"1: SETCC v16.4, cr0.lt",
		"1: CMPLI v0.4, $65535",
		"1: SETCC v17.4, cr0.eq",
		"1: CMPLI v0.4, $32768",
		"1: SETCC v18.4, cr0.eq",
		"1: LIS v19.8, $32767",
		"1: ORI v19.8, v19.8, $65535",
		"1: LI v20.4, $-56",
		"1: LI v21.8, $0",
		"1: MR v22.4, v0.4",
		"1: BLR mask=0",
		NULL
	};

	expect_function("edges word 8", 8, ir64, expected64);
}

/* Checks the displacements at the edges of the 16-bit field and of the doubleword form, and a constant address. */
static void
test_ppc_text_memory_edges(void)
{
	static const char *const ir64[] = {
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  v2 = load.i8 [v1+32767] align 1",
		"  v3 = load.i8 [v1+32768] align 1",
		"  v4 = load.i8 [v1-32768] align 1",
		"  v5 = load.i8 [v1-32769] align 1",
		"  v6 = load.i32 [v1+32764] align 4",
		"  v7 = load.i32 [v1+32765] align 1",
		"  v8 = load.i64 [v1+32764] align 4",
		"  v9 = load.i64 [v1+4] align 4",
		"  v10 = load.i64 [v1+2] align 4",
		"  v11 = load.i32 [65536+4] align 4",
		"  store.i8 [v1+0], 200 align 1",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: LOAD v1.4, [v0+32767].1",
		"1: ADDIS v12.8, v0.8, $1",
		"1: ADDI v11.8, v12.8, $-32768",
		"1: LOAD v2.4, [v11+0].1",
		"1: LOAD v3.4, [v0-32768].1",
		"1: ADDIS v14.8, v0.8, $-1",
		"1: ADDI v13.8, v14.8, $32767",
		"1: LOAD v4.4, [v13+0].1",
		"1: LOAD v5.4, [v0+32764].4",
		"1: ADDI v15.8, v0.8, $32765",
		"1: LOAD v6.4, [v15+0].4",
		"1: ADDI v16.8, v0.8, $32764",
		"1: LOAD v7.8, [v16+0].8",
		"1: LOAD v8.8, [v0+4].8",
		"1: ADDI v17.8, v0.8, $2",
		"1: LOAD v9.8, [v17+0].8",
		"1: LIS v18.8, $1",
		"1: LOAD v10.4, [v18+4].4",
		"1: LI v19.4, $-56",
		"1: STORE [v0+0].1, v19.4",
		"1: BLR mask=0",
		NULL
	};

	expect_function("memory edges word 8", 8, ir64, expected64);
}

/* Checks the edge of the inline block copy and fill, and that a call is noted in the function and in the parameter area. */
static void
test_ppc_text_block_edges(void)
{
	static const char *const ir64[] = {
		"func $f global (i64 v1, i64 v2, i32 v3) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 32 align 8",
		"  memcpy [v1], [v2] size 33 align 8",
		"  memset [v1], 421 size 3 align 1",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected64[] = {
		"1: LOAD v3.8, [v1+0].8",
		"1: STORE [v0+0].8, v3.8",
		"1: LOAD v4.8, [v1+8].8",
		"1: STORE [v0+8].8, v4.8",
		"1: LOAD v5.8, [v1+16].8",
		"1: STORE [v0+16].8, v5.8",
		"1: LOAD v6.8, [v1+24].8",
		"1: STORE [v0+24].8, v6.8",
		"1: MR %r3.8, v0.8",
		"1: MR %r4.8, v1.8",
		"1: LI %r5.8, $33",
		"1: BL $memcpy call, {gpr=3 fpr=0}",
		"1: NOP_AFTER_CALL",
		"1: LI v7.4, $165",
		"1: STORE [v0+0].1, v7.4",
		"1: LI v8.4, $165",
		"1: STORE [v0+1].1, v8.4",
		"1: LI v9.4, $165",
		"1: STORE [v0+2].1, v9.4",
		"1: BLR mask=0",
		NULL
	};
	struct fixture fx;
	char text[256];
	const char *pointer_type;
	unsigned word;

	expect_function("block edges word 8", 8, ir64, expected64);

	/* The function knows it makes a call; the 64-bit CPU also reserves the parameter area. */
	for (word = 4;
	     word <= 8;
	     word += 4) {
		pointer_type = word == 8 ? "i64" : "i32";
		sprintf(text, "func $f global (%s v1, %s v2) -> void {\nb0:\n  memcpy [v1], [v2] size 32 align 4\n  ret\n}\n", pointer_type, pointer_type);
		fixture_parse_text(&fx, word, text, strlen(text));
		if (fx.parsed)
			fixture_lower(&fx, "f");

		if (fx.lowered) {
			CHECK_I64(fx.out.has_calls, 0);
			CHECK_U64(fx.isel.max_call_stack, 0);
		}

		fixture_free(&fx);

		sprintf(text, "func $f global (%s v1, %s v2) -> void {\nb0:\n  memcpy [v1], [v2] size 33 align 4\n  ret\n}\n", pointer_type, pointer_type);
		fixture_parse_text(&fx, word, text, strlen(text));
		if (fx.parsed)
			fixture_lower(&fx, "f");

		if (fx.lowered) {
			CHECK_I64(fx.out.has_calls, 1);
			CHECK_U64(fx.isel.max_call_stack, word == 8 ? 64 : 0);
		}

		fixture_free(&fx);

		/* A larger area that the function already needs stays, a smaller one grows to the area of the call. */
		fixture_parse_text(&fx, word, text, strlen(text));
		fx.call_stack_start = 200;
		if (fx.parsed)
			fixture_lower(&fx, "f");

		if (fx.lowered)
			CHECK_U64(fx.isel.max_call_stack, 200);

		fixture_free(&fx);

		fixture_parse_text(&fx, word, text, strlen(text));
		fx.call_stack_start = 8;
		if (fx.parsed)
			fixture_lower(&fx, "f");

		if (fx.lowered)
			CHECK_U64(fx.isel.max_call_stack, word == 8 ? 64 : 8);

		fixture_free(&fx);
	}
}

/* Checks a constant condition with bits above the low byte, the return of a 64-bit pair, a dense switch of three cases and that a fused branch consumes the comparison. */
static void
test_ppc_text_special(void)
{
	static const char *const constant_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  cbr 256, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"1: B b2",
		"2: LI v1.4, $1",
		"2: MR %r3.4, v1.4",
		"2: BLR mask=1",
		"3: LI v2.4, $0",
		"3: MR %r3.4, v2.4",
		"3: BLR mask=1",
		NULL
	};
	static const char *const imm_switch_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  switch.i8 0x1ff [7: b2, 255: b1] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		NULL
	};
	static const char *const imm_switch_expected[] = {
		"1: B b2",
		"2: LI v0.4, $1",
		"2: MR %r3.4, v0.4",
		"2: BLR mask=1",
		"3: LI v1.4, $2",
		"3: MR %r3.4, v1.4",
		"3: BLR mask=1",
		"4: LI v2.4, $3",
		"4: MR %r3.4, v2.4",
		"4: BLR mask=1",
		NULL
	};
	static const char *const pair_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const pair_expected[] = {
		"1: MR %r3.4, v1.4",
		"1: MR %r4.4, v0.4",
		"1: BLR mask=3",
		NULL
	};
	static const char *const chain_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [1: b1, 2: b2, 3: b3] default b4",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"b4:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const chain_expected[] = {
		"1: CMPI v0.4, $1",
		"1: BC cr0.eq, b2",
		"1: B b6",
		"2: LI v1.4, $1",
		"2: MR %r3.4, v1.4",
		"2: BLR mask=1",
		"3: LI v2.4, $2",
		"3: MR %r3.4, v2.4",
		"3: BLR mask=1",
		"4: LI v3.4, $3",
		"4: MR %r3.4, v3.4",
		"4: BLR mask=1",
		"5: LI v4.4, $0",
		"5: MR %r3.4, v4.4",
		"5: BLR mask=1",
		"6: CMPI v0.4, $2",
		"6: BC cr0.eq, b3",
		"6: B b7",
		"7: CMPI v0.4, $3",
		"7: BC cr0.eq, b4",
		"7: B b5",
		NULL
	};
	static const char *const fused_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.eq.i32 v1, v2",
		"  cbr v3, b1, b1",
		"b1:",
		"  ret 0",
		"}",
		NULL
	};
	struct fixture fx;

	expect_function("constant branch", 4, constant_ir, constant_expected);
	expect_function("constant switch", 4, imm_switch_ir, imm_switch_expected);
	expect_function("pair return", 4, pair_ir, pair_expected);
	expect_function("dense chain", 4, chain_ir, chain_expected);

	/* The branch consumes the comparison it was fused with. */
	fixture_parse(&fx, 8, fused_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK(fx.isel.fused_compare == NULL);
		CHECK_U64(count_opcode(&fx.out, PPC_SETCC), 0);
		CHECK_U64(count_opcode(&fx.out, PPC_BC), 1);
	}

	fixture_free(&fx);
}

/* Checks a symbol that is an operand of a load and a copy: the CPU's own code makes its address in a register. */
static void
test_ppc_text_symbol_operand(void)
{
	static const char *const ir[] = {
		"declare object $g",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = load.i32 [$g+4] align 4",
		"  v2 = copy.i32 $g+8",
		"  ret v1",
		"}",
		NULL
	};
	struct fixture fx;
	struct zc_buf actual;
	char expected[512];
	uint32_t symbol;

	/* The hook of the test writes "LI dest, 256 * symbol + offset". */
	fixture_parse(&fx, 4, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		symbol = ir_symbol_find(&fx.module, "g");
		sprintf(expected, "1: LI v2.4, $%ld\n1: LOAD v0.4, [v2+4].4\n1: LI v1.4, $%ld\n1: MR %%r3.4, v0.4\n1: BLR mask=1\n", (long)symbol * 256, (long)symbol * 256 + 8);
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.out);
		compare_text("symbol operand", (const char *)actual.data, expected);
		zc_buf_free(&actual);
	}

	fixture_free(&fx);
}

/* One operand of a described instruction: the first letter says what it is (r register, i immediate, m memory, b block, s symbol). */
static struct cg_operand
sample_operand(
	char kind,
	unsigned number,
	int64_t immediate)
{
	struct cg_operand operand;

	switch (kind) {
	case 'r':
		operand = cg_opd_reg(CG_VREG_BASE + number, 4);
		break;

	case 'i':
		operand = cg_opd_imm(immediate, 8);
		break;

	case 'm':
		operand = cg_opd_mem(CG_VREG_BASE + number, CG_REG_NONE, 1, 8, 4);
		break;

	case 'b':
		operand = cg_opd_block(3);
		break;

	default:
		operand = cg_opd_sym(1, 0, CG_REF_CALL);
		break;
	}

	return operand;
}

/* Writes the registers of a list as "r3,r4,cr0" (the empty text for no list). */
static void
list_text(
	char *text,
	const cg_reg *list)
{
	struct zc_buf buffer;
	unsigned number;

	text[0] = '\0';
	if (list == NULL)
		return;

	zc_buf_init(&buffer);
	for (number = 0;
	     list[number] != CG_REG_NONE;
	     number++) {
		if (number != 0)
			zc_buf_putc(&buffer, ',');

		print_register(&buffer, list[number]);
	}

	zc_buf_putc(&buffer, 0);
	strcpy(text, (const char *)buffer.data);
	zc_buf_free(&buffer);
}

/* What the allocator is to be told about one instruction: operand flags (U use, D def, B both, - none), implicit uses and defs, and the properties. */
struct info_case {
	uint32_t opcode;
	const char *shape;
	int64_t first_immediate;
	int64_t second_immediate;
	const char *flags;
	const char *uses;
	const char *defs;
	int terminator;
	int call;
	int copy;
};

/* The table of what ppc_operand_info says of every opcode, written by hand from the descriptions of the instructions (which registers they read and write). */
static const struct info_case info_cases[] = {
	{ PPC_LI, "ri", 0, 5, "D-", "", "", 0, 0, 0 },
	{ PPC_LIS, "ri", 0, 5, "D-", "", "", 0, 0, 0 },
	{ PPC_ADDI, "rri", 0, 5, "DU-", "", "", 0, 0, 0 },
	{ PPC_ADDI, "rm", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_ADDIS, "rri", 0, 5, "DU-", "", "", 0, 0, 0 },
	{ PPC_ADD, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_ADDC, "rrr", 0, 0, "DUU", "", "%xer", 0, 0, 0 },
	{ PPC_ADDE, "rrr", 0, 0, "DUU", "%xer", "%xer", 0, 0, 0 },
	{ PPC_ADDZE, "rr", 0, 0, "DU", "%xer", "%xer", 0, 0, 0 },
	{ PPC_SUBF, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_SUBFC, "rrr", 0, 0, "DUU", "", "%xer", 0, 0, 0 },
	{ PPC_SUBFE, "rrr", 0, 0, "DUU", "%xer", "%xer", 0, 0, 0 },
	{ PPC_SUBFZE, "rr", 0, 0, "DU", "%xer", "%xer", 0, 0, 0 },
	{ PPC_SUBFIC, "rri", 0, 5, "DU-", "", "%xer", 0, 0, 0 },
	{ PPC_NEG, "rr", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_MULL, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_MULLI, "rri", 0, 5, "DU-", "", "", 0, 0, 0 },
	{ PPC_MULHWU, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_DIVS, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_DIVU, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_AND, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_ANDC, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_OR, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_XOR, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_NOR, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_ANDI_DOT, "rri", 0, 5, "DU-", "", "%cr0", 0, 0, 0 },
	{ PPC_ORI, "rri", 0, 5, "DU-", "", "", 0, 0, 0 },
	{ PPC_ORIS, "rri", 0, 5, "DU-", "", "", 0, 0, 0 },
	{ PPC_XORI, "rri", 0, 5, "DU-", "", "", 0, 0, 0 },
	{ PPC_XORIS, "rri", 0, 5, "DU-", "", "", 0, 0, 0 },
	{ PPC_SL, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_SR, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_SRA, "rrr", 0, 0, "DUU", "", "%xer", 0, 0, 0 },
	{ PPC_SRAI, "rri", 0, 5, "DU-", "", "%xer", 0, 0, 0 },
	{ PPC_RLWINM, "rrii", 0, 5, "DU--", "", "", 0, 0, 0 },
	{ PPC_RLWIMI, "rrii", 0, 5, "BU--", "", "", 0, 0, 0 },
	{ PPC_RLDICL, "rrii", 0, 5, "DU--", "", "", 0, 0, 0 },
	{ PPC_RLDICR, "rrii", 0, 5, "DU--", "", "", 0, 0, 0 },
	{ PPC_EXTSB, "rr", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_EXTSH, "rr", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_EXTSW, "rr", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_MR, "rr", 0, 0, "DU", "", "", 0, 0, 1 },
	{ PPC_CMP, "rr", 0, 0, "UU", "", "%cr0", 0, 0, 0 },
	{ PPC_CMPL, "rr", 0, 0, "UU", "", "%cr0", 0, 0, 0 },
	{ PPC_CMPI, "ri", 0, 5, "U-", "", "%cr0", 0, 0, 0 },
	{ PPC_CMPLI, "ri", 0, 5, "U-", "", "%cr0", 0, 0, 0 },
	{ PPC_SETCC, "rii", 0, 0, "D--", "%cr0", "", 0, 0, 0 },
	{ PPC_SETCC, "rii", 1, 0, "D--", "%cr1", "", 0, 0, 0 },
	{ PPC_CROR, "iii", 0, 0, "---", "%cr1", "%cr1", 0, 0, 0 },
	{ PPC_LOAD, "rm", 0, 0, "D-", "", "", 0, 0, 0 },
	{ PPC_STORE, "mr", 0, 0, "-U", "", "", 0, 0, 0 },
	{ PPC_LOADX, "rm", 0, 0, "D-", "", "", 0, 0, 0 },
	{ PPC_STOREX, "mr", 0, 0, "-U", "", "", 0, 0, 0 },
	{ PPC_STU, "mr", 0, 0, "-U", "", "", 0, 0, 0 },
	{ PPC_LFS, "rm", 0, 0, "D-", "", "", 0, 0, 0 },
	{ PPC_LFD, "rm", 0, 0, "D-", "", "", 0, 0, 0 },
	{ PPC_STFS, "mr", 0, 0, "-U", "", "", 0, 0, 0 },
	{ PPC_STFD, "mr", 0, 0, "-U", "", "", 0, 0, 0 },
	{ PPC_B, "b", 0, 0, "-", "", "", 1, 0, 0 },
	{ PPC_BC, "iib", 0, 0, "---", "%cr0", "", 1, 0, 0 },
	{ PPC_BC, "iib", 1, 0, "---", "%cr1", "", 1, 0, 0 },
	{ PPC_BL, "si", 0, 0, "--", "", "", 0, 1, 0 },
	{ PPC_BCTR, "", 0, 0, "", "%ctr", "", 1, 0, 0 },
	{ PPC_BCTRL, "i", 0, 0, "-", "%ctr", "", 0, 1, 0 },
	{ PPC_BLR, "i", 0, 0, "-", "", "", 1, 0, 0 },
	{ PPC_MTCTR, "r", 0, 0, "U", "", "%ctr", 0, 0, 0 },
	{ PPC_MFLR, "r", 0, 0, "D", "%lr", "", 0, 0, 0 },
	{ PPC_MTLR, "r", 0, 0, "U", "", "%lr", 0, 0, 0 },
	{ PPC_JMP_TABLE, "ri", 0, 0, "U-", "", "", 1, 0, 0 },
	{ PPC_JT_TARGET, "b", 0, 0, "-", "", "", 1, 0, 0 },
	{ PPC_CR6_SET, "", 0, 0, "", "", "%cr6", 0, 0, 0 },
	{ PPC_CR6_CLEAR, "", 0, 0, "", "", "%cr6", 0, 0, 0 },
	{ PPC_TOC_RESTORE, "", 0, 0, "", "", "", 0, 0, 0 },
	{ PPC_NOP_AFTER_CALL, "", 0, 0, "", "", "", 0, 0, 0 },
	{ PPC_ALLOCA_ADDR, "r", 0, 0, "D", "", "", 0, 0, 0 },
	{ PPC_GOT_BASE, "r", 0, 0, "D", "", "%lr", 0, 0, 0 },
	{ PPC_PCREL_ADDR, "rs", 0, 0, "D-", "", "%lr", 0, 0, 0 },
	{ PPC_FADD, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_FSUB, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_FMUL, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_FDIV, "rrr", 0, 0, "DUU", "", "", 0, 0, 0 },
	{ PPC_FNEG, "rr", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_FABS, "rr", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_FMR, "rr", 0, 0, "DU", "", "", 0, 0, 1 },
	{ PPC_FCMPU, "rr", 0, 0, "UU", "", "%cr1", 0, 0, 0 },
	{ PPC_FRSP, "rr", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_FCTIWZ, "rr", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_FCTIDZ, "rr", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_FCFID, "rr", 0, 0, "DU", "", "", 0, 0, 0 },
	{ PPC_LWARX, "rm", 0, 0, "D-", "", "", 0, 0, 0 },
	{ PPC_STWCX, "mr", 0, 0, "-U", "", "%cr0", 0, 0, 0 },
	{ PPC_LDARX, "rm", 0, 0, "D-", "", "", 0, 0, 0 },
	{ PPC_STDCX, "mr", 0, 0, "-U", "", "%cr0", 0, 0, 0 },
	{ PPC_SYNC, "", 0, 0, "", "", "", 0, 0, 0 },
	{ PPC_LWSYNC, "", 0, 0, "", "", "", 0, 0, 0 },
	{ PPC_ISYNC, "", 0, 0, "", "", "", 0, 0, 0 },
	{ PPC_TRAP, "", 0, 0, "", "", "", 0, 0, 0 },
	{ PPC_ATOMIC_RMW_LOOP, "i", 0x401, 0, "-", "%r3,%r4", "%r5", 0, 0, 0 },
	{ PPC_CMPXCHG_LOOP, "i", 4, 0, "-", "%r3,%r4,%r5", "%r6", 0, 0, 0 }
};

/* Checks what ppc_operand_info says of every opcode, and that the table covers every opcode. */
static void
test_ppc_operand_info(void)
{
	unsigned char covered[PPC_OP_LIMIT];
	struct cg_inst inst;
	struct cg_operand_info info;
	char flags[CG_MAX_OPERANDS + 1];
	char uses[256];
	char defs[256];
	char clobbers[256];
	unsigned number;
	unsigned position;
	unsigned count;
	int64_t immediate;
	char expected_flag;

	memset(covered, 0, sizeof(covered));
	for (number = 0;
	     number < sizeof(info_cases) / sizeof(info_cases[0]);
	     number++) {
		count = (unsigned)strlen(info_cases[number].shape);
		memset(&inst, 0, sizeof(inst));
		inst.opcode = info_cases[number].opcode;
		inst.operand_count = count;
		covered[inst.opcode] = 1;

		/* The first immediate operand is the case's first number (a CR field or a mask), the others the second. */
		immediate = info_cases[number].first_immediate;
		for (position = 0;
		     position < count;
		     position++) {
			inst.op[position] = sample_operand(info_cases[number].shape[position], position, immediate);
			if (info_cases[number].shape[position] == 'i')
				immediate = info_cases[number].second_immediate;
		}

		/* Immediate operands of the two instructions that read the operand of a condition register field or a call's packed registers. */
		if (inst.opcode == PPC_SETCC)
			inst.op[1] = cg_opd_imm(info_cases[number].first_immediate, 8);

		if (inst.opcode == PPC_BC)
			inst.op[0] = cg_opd_imm(info_cases[number].first_immediate, 8);

		if (inst.opcode == PPC_BL)
			inst.op[1] = cg_opd_imm(2 + 16 * 1, 8);

		if (inst.opcode == PPC_BCTRL)
			inst.op[0] = cg_opd_imm(1, 8);

		if (inst.opcode == PPC_BLR)
			inst.op[0] = cg_opd_imm(3, 8);

		ppc_operand_info(&inst, &info);

		/* The flag of each operand. */
		for (position = 0;
		     position < count;
		     position++) {
			expected_flag = info_cases[number].flags[position];
			flags[position] = '-';
			if (info.flags[position] == CG_USE)
				flags[position] = 'U';
			else if (info.flags[position] == CG_DEF)
				flags[position] = 'D';
			else if (info.flags[position] == (CG_USE | CG_DEF))
				flags[position] = 'B';

			if (inst.op[position].kind != CG_OPD_REG && expected_flag == '-' && info.flags[position] == 0)
				flags[position] = '-';
		}

		flags[count] = '\0';
		CHECK_STR(flags, info_cases[number].flags);

		/* The registers the instruction touches without naming. */
		if (inst.opcode == PPC_BL) {
			list_text(uses, info.implicit_uses);
			CHECK_STR(uses, "%r3,%r4,%f1");
			CHECK(info.clobbers != NULL);
			CHECK(info.implicit_defs != NULL);
		} else if (inst.opcode == PPC_BCTRL) {
			list_text(uses, info.implicit_uses);
			CHECK_STR(uses, "%r3,%ctr");
			CHECK(info.clobbers != NULL);
			CHECK(info.implicit_defs != NULL);
		} else if (inst.opcode == PPC_BLR) {
			list_text(uses, info.implicit_uses);
			CHECK_STR(uses, "%r3,%r4");
			CHECK(info.clobbers == NULL);
		} else if (inst.opcode == PPC_ATOMIC_RMW_LOOP) {
			/* The loop destroys r6 (the new value), r7, r8 and cr0, and nothing the operands name. */
			list_text(uses, info.implicit_uses);
			list_text(defs, info.implicit_defs);
			CHECK_STR(uses, info_cases[number].uses);
			CHECK_STR(defs, info_cases[number].defs);
			CHECK(info.clobbers != NULL);
			list_text(clobbers, info.clobbers);
			CHECK_STR(clobbers, "%r6,%r7,%r8,%cr0");
		} else if (inst.opcode == PPC_CMPXCHG_LOOP) {
			/* The loop destroys r7, r8 and cr0. */
			list_text(uses, info.implicit_uses);
			list_text(defs, info.implicit_defs);
			CHECK_STR(uses, info_cases[number].uses);
			CHECK_STR(defs, info_cases[number].defs);
			CHECK(info.clobbers != NULL);
			list_text(clobbers, info.clobbers);
			CHECK_STR(clobbers, "%r7,%r8,%cr0");
		} else {
			list_text(uses, info.implicit_uses);
			list_text(defs, info.implicit_defs);
			CHECK_STR(uses, info_cases[number].uses);
			CHECK_STR(defs, info_cases[number].defs);
			CHECK(info.clobbers == NULL);
		}

		CHECK_I64(info.is_terminator, info_cases[number].terminator);
		CHECK_I64(info.is_call, info_cases[number].call);
		CHECK_I64(info.is_copy, info_cases[number].copy);
		for (position = 0;
		     position < CG_MAX_OPERANDS;
		     position++) {
			CHECK_I64(info.tied[position], -1);
			CHECK_U64(info.fixed[position], CG_REG_NONE);
			CHECK_U64(info.flags[position] & CG_EARLY_DEF, 0);
		}
	}

	/* Every opcode has a case. */
	for (number = 1;
	     number < PPC_OP_LIMIT;
	     number++) {
		if (!covered[number])
			printf("  opcode %s has no case\n", opcode_name(number));

		CHECK(covered[number]);
	}

	/* A call with the most argument registers, and a move whose operand is not a register (a frame slot address). */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = PPC_BL;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
	inst.op[1] = cg_opd_imm(8 + 16 * 13, 8);
	ppc_operand_info(&inst, &info);
	list_text(uses, info.implicit_uses);
	CHECK_STR(uses, "%r3,%r4,%r5,%r6,%r7,%r8,%r9,%r10,%f1,%f2,%f3,%f4,%f5,%f6,%f7,%f8,%f9,%f10,%f11,%f12,%f13");

	inst.opcode = PPC_MR;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(PPC_R3, 8);
	inst.op[1] = cg_opd_imm(0, 8);
	ppc_operand_info(&inst, &info);
	CHECK_I64(info.is_copy, 0);

	/* The registers a call destroys include r0, r3 to r12, f0 to f13, cr0, cr1, cr5 to cr7, the link, count and exception registers, and nothing that survives a call. */
	inst.opcode = PPC_BL;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
	inst.op[1] = cg_opd_imm(0, 8);
	ppc_operand_info(&inst, &info);
	list_text(defs, info.clobbers);
	CHECK_STR(defs, "%r0,%r3,%r4,%r5,%r6,%r7,%r8,%r9,%r10,%r11,%r12,%f0,%f1,%f2,%f3,%f4,%f5,%f6,%f7,%f8,%f9,%f10,%f11,%f12,%f13,%cr0,%cr1,%cr5,%cr6,%cr7,%lr,%ctr,%xer");
	list_text(defs, info.implicit_defs);
	CHECK_STR(defs, "%r3,%r4,%f1,%f2,%f3,%f4,%f5,%f6,%f7,%f8");
}

/* Checks the successors of the terminators. */
static void
test_ppc_successors(void)
{
	struct cg_inst inst;
	struct zc_vec succs;
	const uint32_t *entry;

	/* A jump, a conditional branch and a table entry each reach one block. */
	zc_vec_init(&succs, sizeof(uint32_t));
	memset(&inst, 0, sizeof(inst));
	inst.opcode = PPC_B;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_block(5);
	ppc_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	entry = zc_vec_at(&succs, 0);
	CHECK_U64(*entry, 5);

	inst.opcode = PPC_BC;
	inst.operand_count = 3;
	inst.op[0] = cg_opd_imm(0, 8);
	inst.op[1] = cg_opd_imm(PPC_CC_EQ, 8);
	inst.op[2] = cg_opd_block(9);
	ppc_successors(&inst, &succs);
	CHECK_U64(succs.count, 2);
	entry = zc_vec_at(&succs, 1);
	CHECK_U64(*entry, 9);

	inst.opcode = PPC_JT_TARGET;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_block(12);
	ppc_successors(&inst, &succs);
	CHECK_U64(succs.count, 3);
	entry = zc_vec_at(&succs, 2);
	CHECK_U64(*entry, 12);

	/* The table jump, the count register jump and the return reach nothing themselves. */
	inst.opcode = PPC_JMP_TABLE;
	ppc_successors(&inst, &succs);
	inst.opcode = PPC_BCTR;
	ppc_successors(&inst, &succs);
	inst.opcode = PPC_BLR;
	ppc_successors(&inst, &succs);
	CHECK_U64(succs.count, 3);

	zc_vec_free(&succs);
}

/* Checks that the operations the core owns were all lowered by some test, that no instruction read more than two registers of one class and that the constant helper makes what the instruction forms hold. */
static void
test_ppc_constant_helper_and_coverage(void)
{
	static const int owned[] = {
		IR_COPY, IR_CONST, IR_SLOTADDR, IR_ADD, IR_SUB, IR_MUL, IR_SDIV, IR_UDIV, IR_SREM, IR_UREM,
		IR_AND, IR_OR, IR_XOR, IR_SHL, IR_LSHR, IR_ASHR, IR_NEG, IR_NOT, IR_ICMP, IR_SEXT, IR_ZEXT, IR_TRUNC,
		IR_LOAD, IR_STORE, IR_MEMCPY, IR_MEMSET, IR_BR, IR_CBR, IR_SWITCH, IR_RET, IR_UNREACHABLE
	};
	struct ppc_isel isel;
	struct cg_block *block;
	struct zc_arena arena;
	struct cg_func func;
	cg_reg reg;
	unsigned number;
	unsigned word;
	static const uint64_t values32[] = { 0, 1, 0x7fff, 0x8000, 0xffff, 0x10000, 0x12345678U, 0x80000000U, 0xffffffffU };

	/* Every operation was lowered. */
	for (number = 0;
	     number < sizeof(owned) / sizeof(owned[0]);
	     number++) {
		if (!covered_operations[owned[number]])
			printf("  operation %s was never lowered\n", ir_op_name((enum ir_op)owned[number]));

		CHECK(covered_operations[owned[number]]);
	}

	/* One instruction reads at most two registers of a class (the spill scratch registers are two). */
	CHECK(most_uses_in_one_class <= 2);
	CHECK(most_uses_in_one_class >= 2);

	/* ppc_isel_constant by itself: the number of instructions of the 32-bit and 64-bit constants. */
	for (word = 4;
	     word <= 8;
	     word += 4) {
		zc_arena_init(&arena, 0);
		cg_func_init(&func, &arena, "k");
		block = cg_block_new(&func);
		memset(&isel, 0, sizeof(isel));
		isel.out = &func;
		isel.variant.word = word;
		isel.current = block->index;
		for (number = 0;
		     number < sizeof(values32) / sizeof(values32[0]);
		     number++) {
			reg = ppc_isel_constant(&isel, values32[number], 4);
			CHECK(reg >= CG_VREG_BASE);
		}

		/* The nine constants take 1, 1, 1, 2, 2, 1, 2, 1 and 1 instructions (0x10000 and 0x80000000 are a lis alone). */
		CHECK_U64(cg_inst_count(block), 12);
		if (word == 8) {
			reg = ppc_isel_constant(&isel, Q(0x12345678U, 0x9abcdef0U), 8);
			CHECK(reg >= CG_VREG_BASE);
			CHECK_U64(cg_inst_count(block), 12 + 5);
		}

		cg_func_free(&func);
		zc_arena_free(&arena);
	}
}

int
main(void)
{
	/* The expected texts. */
	test_ppc_text_add_sub();
	test_ppc_text_constants();
	test_ppc_text_logic();
	test_ppc_text_shifts();
	test_ppc_text_mul_div();
	test_ppc_text_compare();
	test_ppc_text_convert();
	test_ppc_text_memory();
	test_ppc_text_float_access();
	test_ppc_text_float_unaligned();
	test_ppc_text_branches();
	test_ppc_text_switch();
	test_ppc_text_block();
	test_ppc_text_symbol_operand();
	test_ppc_text_edges();
	test_ppc_text_memory_edges();
	test_ppc_text_block_edges();
	test_ppc_text_special();

	/* The description of every opcode and the successors. */
	test_ppc_operand_info();
	test_ppc_successors();

	/* The meaning of the MIR, by running it. */
	test_ppc_semantic_binary();
	test_ppc_semantic_compare();
	test_ppc_semantic_unary_and_convert();
	test_ppc_semantic_return_extension();
	test_ppc_semantic_memory();
	test_ppc_semantic_block();
	test_ppc_semantic_switch();

	/* Coverage of the operations, last. */
	test_ppc_constant_helper_and_coverage();

	return check_report("test_ppc_isel");
}
