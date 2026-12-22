/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the instruction selection of the 64-bit PowerPC: the
 * lowering of a whole IR function by p64_lower_function, which calls the
 * shared core for most instructions and owns the parameters, the calls, the
 * returns of aggregates, the symbol addresses, the dynamic allocation and the
 * variable argument lists.
 *
 * Three kinds of check are made.  The MIR text of small functions is compared
 * with a text written by hand from the calling convention (the parameter
 * save area, the registers of each argument, the order the bytes of a part
 * sit in a register in big endian) and from the shapes the selection
 * promises: operands are written destination first, "vN" is virtual register
 * N (the registers of the IR function first, in order, then the temporaries
 * the selection makes), "%name" a physical register, ".N" the size of the
 * register or of the access in bytes, "sN" a frame slot, "$name" a symbol and
 * "toc" or "call" how a symbol is reached.  A call's packed operand is
 * written {gpr= fpr= psa=}.  Second, over many generated signatures a caller
 * and a callee are lowered and checked against each other: every register
 * the call reads is written before it, every register the callee reads at
 * its entry is one the call writes, and the save area size the call reports
 * is the one the layout gives.  Third, the description of the return in
 * every mask of registers (r3, r4 and f1 to f8) is checked.  Fourth, the MIR
 * of functions that pass, receive and return arguments of every kind (integers
 * of each width, floats, homogeneous floating aggregates of one to nine
 * members, aggregates of 1 to 96 bytes, variable arguments, calls through a
 * pointer, references to data through the TOC pointer, very long argument
 * lists, and generated signatures) is run on a small simulated machine with a
 * callee that destroys what the convention lets it destroy; the registers and
 * memory the callee sees and the values the function returns are compared with
 * what the ELF V2 rules, written again in the test, say.
 */

#include <signal.h>
#include <stdarg.h>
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

/* The names of the condition bits of a branch or a set, indexed by enum ppc_cond. */
static const char *const condition_names[8] = {
	"lt", "ge", "gt", "le", "eq", "ne", "un", "nu"
};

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

/* Returns the word that follows a symbol operand and says how the symbol is reached. */
static const char *
reference_name(
	enum cg_sym_ref ref)
{
	/* The kinds of reference the selection makes. */
	switch (ref) {
	case CG_REF_CALL:
		return " call";
	case CG_REF_GOT:
		return " got";
	case CG_REF_TLS_LE:
		return " tls_le";
	case CG_REF_TLS_IE:
		return " tls_ie";
	case CG_REF_TLS_GD:
		return " tls_gd";
	default:
		break;
	}

	/* Any other reference is relative to the TOC pointer. */
	return " toc";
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
		zc_buf_printf(out, "{gpr=%lu fpr=%lu psa=%lu}", packed & 15UL, (packed >> 4) & 15UL, packed >> 8);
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
		if (operand->u.mem.symbol != 0) {
			print_symbol(out, module, operand->u.mem.symbol, 0);
			zc_buf_printf(out, "%s ", reference_name(operand->u.mem.ref));
		}

		if (operand->u.mem.slot >= 0)
			zc_buf_printf(out, "s%ld", (long)operand->u.mem.slot);
		else
			print_register(out, operand->u.mem.base);

		zc_buf_printf(out, "%+ld", (long)operand->u.mem.disp);
		zc_buf_printf(out, "].%u", operand->size);
		break;

	case CG_OPD_SYM:
		print_symbol(out, module, operand->u.sym.symbol, operand->u.sym.addend);
		zc_buf_puts(out, reference_name(operand->u.sym.ref));
		break;

	case CG_OPD_BLOCK:
		zc_buf_printf(out, "b%u", (unsigned)operand->u.block);
		break;

	default:
		zc_buf_puts(out, "?");
		break;
	}
}

/* Writes the machine function, one instruction a line, from block 0. */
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
	for (block_number = 0;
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
 * One IR module lowered by the 64-bit CPU.
 */
struct fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func out;
	int module_ready;
	int function_ready;
};

/* Frees what a fixture holds. */
static void
fixture_free(
	struct fixture *fx)
{
	if (fx->function_ready)
		cg_func_free(&fx->out);

	if (fx->module_ready)
		ir_module_free(&fx->module);

	zc_arena_free(&fx->arena);
	memset(fx, 0, sizeof(*fx));
}

/* Parses IR text into a fresh module of the 64-bit target. */
static int
fixture_parse_text(
	struct fixture *fx,
	const char *text,
	size_t length)
{
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_p64_isel", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_ppc64, &fx->diag);
	fx->module_ready = 1;

	/* Reads the text. */
	status = ir_parse(text, length, "case.ir", &fx->module);
	CHECK_I64(status, 0);
	return status;
}

/* Parses IR text given as lines ended by NULL. */
static int
fixture_parse(
	struct fixture *fx,
	const char *const *lines)
{
	struct zc_buf text;
	int status;

	/* Joins the lines and reads them. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	status = fixture_parse_text(fx, (const char *)text.data, text.length);
	zc_buf_free(&text);
	return status;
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

/* Lowers the IR function of the given name: 0, or -1 when the lowering reported an error. */
static int
fixture_lower(
	struct fixture *fx,
	const char *name)
{
	const struct ir_func *func;
	int status;

	/* Starts the machine function (afresh when one was lowered before) and lowers into it. */
	if (fx->function_ready)
		cg_func_free(&fx->out);

	func = fixture_function(fx, name);
	if (func == NULL)
		return -1;

	cg_func_init(&fx->out, &fx->arena, name);
	fx->function_ready = 1;
	status = p64_cg_target_ops.lower_function(&fx->out, &fx->module, func, &fx->diag);
	if (status != 0)
		return status;

	/* The flow graph and the rules the allocator relies on. */
	cg_func_compute_cfg(&fx->out, &p64_cg_target_ops);
	status = cg_verify(&fx->out, &p64_cg_target_ops, 0, &fx->diag);
	CHECK_I64(status, 0);
	return status;
}

/*
 * Checks the memory operands of a lowered function: every displacement is 16
 * signed bits, a doubleword load or store has a multiple of 4, and an access
 * to a frame slot of some size lies inside it (the slot of size zero stands
 * for the caller's parameter save area and has no bound).
 */
static void
check_memory_operands(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_slot *slot;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	int64_t disp;
	unsigned size;

	/* Every memory operand of every instruction. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (inst->op[position].kind != CG_OPD_MEM)
					continue;

				disp = inst->op[position].u.mem.disp;
				size = inst->op[position].size;
				CHECK(disp >= -32768 && disp + (int64_t)size - 1 <= 32767);
				if ((inst->opcode == PPC_LOAD || inst->opcode == PPC_STORE) && size == 8)
					CHECK(((uint64_t)disp & 3U) == 0);

				/* An addi on a slot makes an address and reads nothing there. */
				if (inst->opcode == PPC_ADDI)
					continue;

				if (inst->op[position].u.mem.slot >= 0) {
					slot = cg_slot_at(func, (uint32_t)inst->op[position].u.mem.slot);
					if (slot->size != 0)
						CHECK(disp >= 0 && (uint64_t)disp + size <= slot->size);
				}
			}
		}
	}
}

/*
 * Lowers the function f of the IR text and compares the MIR with the expected lines.
 *
 * Bit n of zero_mask marks argument n of the first instruction of the first block (a call) as
 * zero-extended, the way the front end does for an unsigned C type.
 */
static void
expect_function_ext(
	const char *case_name,
	const char *const *ir_lines,
	const char *const *expected_lines,
	unsigned zero_mask)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	const struct ir_func *func;
	struct ir_inst *inst;
	unsigned number;
	int status;

	status = fixture_parse(&fx, ir_lines);
	if (status == 0 && zero_mask != 0) {
		func = fixture_function(&fx, "f");
		inst = ir_inst_at(ir_block_at(func, 0), 0);
		for (number = 0;
		     number < inst->call->arg_count;
		     number++) {
			if ((zero_mask & (1U << number)) != 0)
				inst->call->args[number].ext = IR_EXT_ZERO;
		}
	}

	if (status == 0)
		status = fixture_lower(&fx, "f");

	CHECK_I64(status, 0);
	if (status == 0) {
		check_memory_operands(&fx.out);
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.out);
		zc_buf_init(&expected);
		join_lines(&expected, expected_lines);
		zc_buf_putc(&expected, 0);
		if (getenv("P64_DUMP") != NULL)
			printf("--- %s\n%s", case_name, (const char *)actual.data);

		compare_text(case_name, (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);
	}

	fixture_free(&fx);
}

/* Lowers the function f of the IR text and compares the MIR with the expected lines. */
static void
expect_function(
	const char *case_name,
	const char *const *ir_lines,
	const char *const *expected_lines)
{
	expect_function_ext(case_name, ir_lines, expected_lines, 0);
}

/* Checks the parameters that arrive in registers: narrow and wide integers, and floats that take a floating register and skip the general one. */
static void
test_params_in_registers(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i32 v2, i64 v3, f64 v4, f32 v5) -> i64 {",
		"b0:",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.4, %r3.4",
		"0: MR v1.4, %r4.4",
		"0: MR v2.8, %r5.8",
		"0: FMR v3.8, %f1.8",
		"0: FMR v4.4, %f2.4",
		"0: B b1",
		"1: MR %r3.8, v2.8",
		"1: BLR mask=1",
		NULL
	};

	/* Doublewords 0 to 2 are r3 to r5; the double and the float are f1 and f2 and their doublewords 3 and 4 are skipped. */
	expect_function("params in registers", ir, expected);
}

/* Checks the parameters beyond the eighth doubleword: they are read from the parameter save area, a narrow one from the low bytes of its doubleword. */
static void
test_params_in_the_save_area(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, i64 v9, i64 v10, i16 v11, f64 v12, f32 v13) -> i64 {",
		"b0:",
		"  ret v10",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.8, %r3.8",
		"0: MR v1.8, %r4.8",
		"0: MR v2.8, %r5.8",
		"0: MR v3.8, %r6.8",
		"0: MR v4.8, %r7.8",
		"0: MR v5.8, %r8.8",
		"0: MR v6.8, %r9.8",
		"0: MR v7.8, %r10.8",
		"0: LOAD v8.8, [s0+64].8",
		"0: LOAD v9.8, [s0+72].8",
		"0: LOAD v10.4, [s0+86].2",
		"0: FMR v11.8, %f1.8",
		"0: FMR v12.4, %f2.4",
		"0: B b1",
		"1: MR %r3.8, v9.8",
		"1: BLR mask=1",
		NULL
	};

	/* Doublewords 8 and 9 are at 64 and 72 of the area.  The short is doubleword 10 at 80, its value in the low two bytes, 86 in big endian.  The floats still take f1 and f2. */
	expect_function("params in the save area", ir, expected);
}

/* Checks a call-free function with the thirteenth, fourteenth and later floats: f13 is the last register, the rest are in the area. */
static void
test_float_params_run_out(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, f64 v12, f64 v13, f64 v14, f32 v15) -> f64 {",
		"b0:",
		"  ret v14",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMR v0.8, %f1.8",
		"0: FMR v1.8, %f2.8",
		"0: FMR v2.8, %f3.8",
		"0: FMR v3.8, %f4.8",
		"0: FMR v4.8, %f5.8",
		"0: FMR v5.8, %f6.8",
		"0: FMR v6.8, %f7.8",
		"0: FMR v7.8, %f8.8",
		"0: FMR v8.8, %f9.8",
		"0: FMR v9.8, %f10.8",
		"0: FMR v10.8, %f11.8",
		"0: FMR v11.8, %f12.8",
		"0: FMR v12.8, %f13.8",
		"0: LFD v13.8, [s0+104].8",
		"0: LFS v14.4, [s0+116].4",
		"0: B b1",
		"1: FMR %f1.8, v13.8",
		"1: BLR mask=4",
		NULL
	};

	/* The first thirteen doubles take f1 to f13 and doublewords 0 to 12; the fourteenth is doubleword 13 at 104 of the area and the float after it doubleword 14 at 112, its value in the low word, 116. */
	expect_function("float params run out", ir, expected);
}

/* Checks aggregate parameters: two doublewords, a 12-byte aggregate whose last four bytes sit in the high half of r6, and a 3-byte aggregate that sits in the low bytes of r7. */
static void
test_aggregate_params(void)
{
	static const char *const ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"agg A1 size 12 align 4 leaves 0:i32 4:i32 8:i32",
		"agg A2 size 3 align 1 leaves 0:i8 1:i8 2:i8",
		"func $f global (blk A0 s0, blk A1 s1, blk A2 s2) -> void {",
		"  slot s0 size 16 align 8 taken",
		"  slot s1 size 12 align 4 taken",
		"  slot s2 size 3 align 1 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STORE [s0+0].8, %r3.8",
		"0: STORE [s0+8].8, %r4.8",
		"0: STORE [s1+0].8, %r5.8",
		"0: RLDICL v0.8, %r6.8, $32, $32",
		"0: STORE [s1+8].4, v0.4",
		"0: RLDICL v1.8, %r7.8, $56, $8",
		"0: STORE [s2+0].2, v1.4",
		"0: STORE [s2+2].1, %r7.4",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};

	/* The 12-byte aggregate is a doubleword in r5 and four bytes in the high half of r6 (shifted down 32 to store them).  The 3-byte aggregate is right-justified in r7: its first two bytes are the value shifted down 8, its last the low byte. */
	expect_function("aggregate params", ir, expected);
}

/* Checks floating aggregate parameters: members go to floating registers one by one. */
static void
test_float_aggregate_params(void)
{
	static const char *const ir[] = {
		"agg A0 size 16 align 8 leaves 0:f64 8:f64",
		"agg A1 size 8 align 4 leaves 0:f32 4:f32",
		"func $f global (blk A0 s0, blk A1 s1, f64 v1) -> void {",
		"  slot s0 size 16 align 8 taken",
		"  slot s1 size 8 align 4 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STFD [s0+0].8, %f1.8",
		"0: STFD [s0+8].8, %f2.8",
		"0: STFS [s1+0].4, %f3.4",
		"0: STFS [s1+4].4, %f4.4",
		"0: FMR v0.8, %f5.8",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};

	/* Two doubles are f1 and f2, two floats f3 and f4, the double after them f5. */
	expect_function("float aggregate params", ir, expected);
}

/* Checks an aggregate of 80 bytes: eight doublewords in r3 to r10 and the last two in the save area. */
static void
test_large_aggregate_param(void)
{
	static const char *const ir[] = {
		"agg A0 size 80 align 8",
		"func $f global (blk A0 s0) -> void {",
		"  slot s0 size 80 align 8 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STORE [s0+0].8, %r3.8",
		"0: STORE [s0+8].8, %r4.8",
		"0: STORE [s0+16].8, %r5.8",
		"0: STORE [s0+24].8, %r6.8",
		"0: STORE [s0+32].8, %r7.8",
		"0: STORE [s0+40].8, %r8.8",
		"0: STORE [s0+48].8, %r9.8",
		"0: STORE [s0+56].8, %r10.8",
		"0: LOAD v0.8, [s1+64].8",
		"0: STORE [s0+64].8, v0.8",
		"0: LOAD v1.8, [s1+72].8",
		"0: STORE [s0+72].8, v1.8",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_huge[] = {
		"agg A0 size 128 align 8",
		"func $f global (blk A0 s0) -> void {",
		"  slot s0 size 128 align 8 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_huge[] = {
		"0: STORE [s0+0].8, %r3.8",
		"0: STORE [s0+8].8, %r4.8",
		"0: STORE [s0+16].8, %r5.8",
		"0: STORE [s0+24].8, %r6.8",
		"0: STORE [s0+32].8, %r7.8",
		"0: STORE [s0+40].8, %r8.8",
		"0: STORE [s0+48].8, %r9.8",
		"0: STORE [s0+56].8, %r10.8",
		"0: ADDI v0.8, [s0+64].8",
		"0: ADDI v1.8, [s1+64].8",
		"0: MR %r3.8, v0.8",
		"0: MR %r4.8, v1.8",
		"0: LI v2.8, $64",
		"0: MR %r5.8, v2.8",
		"0: BL $memcpy call, {gpr=3 fpr=0 psa=64}",
		"0: NOP_AFTER_CALL",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};

	/* The tail of the 80-byte value is 16 bytes from byte 64 of it, copied from the save area (the slot of size zero, s1) in doublewords. */
	expect_function("large aggregate param", ir, expected);

	/* The tail of the 128-byte value is 64 bytes, more than is copied inline, so memcpy does it. */
	expect_function("huge aggregate param", ir_huge, expected_huge);
}

/* Checks a parameter list of a function that returns an aggregate through a hidden pointer. */
static void
test_hidden_result_pointer(void)
{
	static const char *const ir[] = {
		"agg A0 size 24 align 8",
		"func $f global (i32 v1) -> blk A0 {",
		"  slot s0 size 24 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v2.8, %r3.8",
		"0: MR v0.4, %r4.4",
		"0: B b1",
		"1: ADDI v1.8, [s0+0].8",
		"1: LOAD v3.8, [v1+0].8",
		"1: STORE [v2+0].8, v3.8",
		"1: LOAD v4.8, [v1+8].8",
		"1: STORE [v2+8].8, v4.8",
		"1: LOAD v5.8, [v1+16].8",
		"1: STORE [v2+16].8, v5.8",
		"1: MR %r3.8, v2.8",
		"1: BLR mask=1",
		NULL
	};

	/* The buffer address arrives in r3 and is kept in v2; the integer is then doubleword 1, in r4.  The return copies 24 bytes to the buffer and returns its address in r3. */
	expect_function("hidden result pointer", ir, expected);
}

/* Checks the returns of aggregates in registers: floating members in f1 and f2, and twelve bytes in r3 and the high half of r4. */
static void
test_aggregate_returns(void)
{
	static const char *const ir_float[] = {
		"agg A0 size 16 align 8 leaves 0:f64 8:f64",
		"func $f global (blk A0 s0) -> blk A0 {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected_float[] = {
		"0: STFD [s0+0].8, %f1.8",
		"0: STFD [s0+8].8, %f2.8",
		"0: B b1",
		"1: ADDI v0.8, [s0+0].8",
		"1: LFD %f1.8, [v0+0].8",
		"1: LFD %f2.8, [v0+8].8",
		"1: BLR mask=12",
		NULL
	};
	static const char *const ir_words[] = {
		"agg A0 size 12 align 4 leaves 0:i32 4:i32 8:i32",
		"func $f global (blk A0 s0) -> blk A0 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected_words[] = {
		"0: STORE [s0+0].8, %r3.8",
		"0: RLDICL v1.8, %r4.8, $32, $32",
		"0: STORE [s0+8].4, v1.4",
		"0: B b1",
		"1: ADDI v0.8, [s0+0].8",
		"1: LOAD %r3.8, [v0+0].8",
		"1: LOAD v2.4, [v0+8].4",
		"1: RLDICR %r4.8, v2.8, $32, $31",
		"1: BLR mask=3",
		NULL
	};

	/* Members in f1 and f2: the return reads both (bits 4 and 8). */
	expect_function("return in f1 and f2", ir_float, expected_float);

	/* The first doubleword is r3, the last four bytes are the high half of r4 (shifted up 32). */
	expect_function("return in r3 and r4", ir_words, expected_words);
}

/* Checks a direct call with integer arguments: each is extended to a doubleword by its type, the call is followed by the word the linker may rewrite, and the result is taken from r3. */
static void
test_direct_call(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global (i32 v1, i8 v2) -> i32 {",
		"b0:",
		"  v3 = call.i32 $g(i32 v1, i8 v2)",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.4, %r3.4",
		"0: MR v1.4, %r4.4",
		"0: B b1",
		"1: EXTSW v3.8, v0.4",
		"1: MR %r3.8, v3.8",
		"1: EXTSB v4.4, v1.4",
		"1: MR %r4.8, v4.8",
		"1: BL $g call, {gpr=2 fpr=0 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: MR v2.4, %r3.4",
		"1: EXTSW %r3.8, v2.4",
		"1: BLR mask=1",
		NULL
	};

	/* An argument with no signedness is extended as signed: extsw for the word, extsb for the byte.  Two doublewords are used, so the packed count is 2, and the area is the 64 bytes of the register homes. */
	expect_function("direct call", ir, expected);
}

/* Checks the extension of a narrow argument by the signedness of its C type, and of a constant argument. */
static void
test_argument_extension(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global (i8 v1, i16 v2, i32 v3) -> void {",
		"b0:",
		"  call.void $g(i8 v1, i16 v2, i32 v3, i8 -2, i16 65535)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.4, %r3.4",
		"0: MR v1.4, %r4.4",
		"0: MR v2.4, %r5.4",
		"0: B b1",
		"1: RLWINM v3.4, v0.4, $0, mb=24 me=31",
		"1: MR %r3.8, v3.8",
		"1: RLWINM v4.4, v1.4, $0, mb=16 me=31",
		"1: MR %r4.8, v4.8",
		"1: RLDICL v5.8, v2.4, $0, $32",
		"1: MR %r5.8, v5.8",
		"1: LI v6.8, $254",
		"1: MR %r6.8, v6.8",
		"1: LI v7.8, $-1",
		"1: MR %r7.8, v7.8",
		"1: BL $g call, {gpr=5 fpr=0 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};

	/* The first three arguments are marked zero-extended and the constant byte too; the last, a constant short, is signed. */
	expect_function_ext("argument extension", ir, expected, 0xFU);
}

/* Checks an indirect call: r2 is saved, the target goes through r12 to the count register, r2 is restored, and a floating argument takes a floating register while its general register is zeroed. */
static void
test_indirect_call(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = call.f64 v1(f64 v2)",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.8, %r3.8",
		"0: FMR v1.8, %f1.8",
		"0: B b1",
		"1: FMR %f1.8, v1.8",
		"1: LI %r3.8, $0",
		"1: STORE [%r1+24].8, %r2.8",
		"1: MR %r12.8, v0.8",
		"1: MTCTR %r12.8",
		"1: BCTRL {gpr=1 fpr=1 psa=64}",
		"1: TOC_RESTORE",
		"1: FMR v2.8, %f1.8",
		"1: FMR %f1.8, v2.8",
		"1: BLR mask=4",
		NULL
	};

	/* The double is f1 and its doubleword 0 is skipped, so r3 is not an argument; it is zeroed so that the call reads only registers that were written. */
	expect_function("indirect call", ir, expected);
}

/* Checks floating arguments in registers of both sizes, and a float that finds no floating register left although a general register is still free. */
static void
test_float_register_arguments(void)
{
	static const char *const ir_sizes[] = {
		"declare func $g",
		"func $f global (f32 v1, f64 v2) -> void {",
		"b0:",
		"  call.void $g(f32 v1, f64 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_sizes[] = {
		"0: FMR v0.4, %f1.4",
		"0: FMR v1.8, %f2.8",
		"0: B b1",
		"1: FMR %f1.4, v0.4",
		"1: FMR %f2.8, v1.8",
		"1: LI %r3.8, $0",
		"1: LI %r4.8, $0",
		"1: BL $g call, {gpr=2 fpr=2 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_exhausted[] = {
		"agg A0 size 16 align 4 leaves 0:f32 4:f32 8:f32 12:f32",
		"declare func $g",
		"func $f global (blk A0 s0, blk A0 s1, blk A0 s2, f32 v1, f32 v2) -> void {",
		"  slot s0 size 16 align 4 taken",
		"  slot s1 size 16 align 4 taken",
		"  slot s2 size 16 align 4 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  v4 = slotaddr s1",
		"  v5 = slotaddr s2",
		"  call.void $g(blk A0 v3, blk A0 v4, blk A0 v5, f32 v1, f32 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_exhausted[] = {
		"0: STFS [s0+0].4, %f1.4",
		"0: STFS [s0+4].4, %f2.4",
		"0: STFS [s0+8].4, %f3.4",
		"0: STFS [s0+12].4, %f4.4",
		"0: STFS [s1+0].4, %f5.4",
		"0: STFS [s1+4].4, %f6.4",
		"0: STFS [s1+8].4, %f7.4",
		"0: STFS [s1+12].4, %f8.4",
		"0: STFS [s2+0].4, %f9.4",
		"0: STFS [s2+4].4, %f10.4",
		"0: STFS [s2+8].4, %f11.4",
		"0: STFS [s2+12].4, %f12.4",
		"0: FMR v0.4, %f13.4",
		"0: STORE [s3+0].4, %r10.4",
		"0: LFS v1.4, [s3+0].4",
		"0: B b1",
		"1: ADDI v2.8, [s0+0].8",
		"1: ADDI v3.8, [s1+0].8",
		"1: ADDI v4.8, [s2+0].8",
		"1: LFS %f1.4, [v2+0].4",
		"1: LFS %f2.4, [v2+4].4",
		"1: LFS %f3.4, [v2+8].4",
		"1: LFS %f4.4, [v2+12].4",
		"1: LFS %f5.4, [v3+0].4",
		"1: LFS %f6.4, [v3+4].4",
		"1: LFS %f7.4, [v3+8].4",
		"1: LFS %f8.4, [v3+12].4",
		"1: LFS %f9.4, [v4+0].4",
		"1: LFS %f10.4, [v4+4].4",
		"1: LFS %f11.4, [v4+8].4",
		"1: LFS %f12.4, [v4+12].4",
		"1: FMR %f13.4, v0.4",
		"1: STFS [s3+0].4, v1.4",
		"1: LOAD %r10.4, [s3+0].4",
		"1: LI %r3.8, $0",
		"1: LI %r4.8, $0",
		"1: LI %r5.8, $0",
		"1: LI %r6.8, $0",
		"1: LI %r7.8, $0",
		"1: LI %r8.8, $0",
		"1: LI %r9.8, $0",
		"1: BL $g call, {gpr=8 fpr=13 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};

	expect_function("float registers of both sizes", ir_sizes, expected_sizes);

	/* Three aggregates of four floats take f1 to f12 and six doublewords; the next float is f13, and the one after it, with no floating register left, is doubleword 7: r10, its bits moved through the temporary slot (s3, after the three slots of the function). */
	expect_function("float with no floating register left", ir_exhausted, expected_exhausted);
}

/* Checks a call that has ten integer arguments. */
static void
test_call_ten_arguments(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global () -> void {",
		"b0:",
		"  call.void $g(i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8, i64 9, i64 10)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: LI v0.8, $9",
		"1: STORE [%r1+96].8, v0.8",
		"1: LI v1.8, $10",
		"1: STORE [%r1+104].8, v1.8",
		"1: LI v2.8, $1",
		"1: MR %r3.8, v2.8",
		"1: LI v3.8, $2",
		"1: MR %r4.8, v3.8",
		"1: LI v4.8, $3",
		"1: MR %r5.8, v4.8",
		"1: LI v5.8, $4",
		"1: MR %r6.8, v5.8",
		"1: LI v6.8, $5",
		"1: MR %r7.8, v6.8",
		"1: LI v7.8, $6",
		"1: MR %r8.8, v7.8",
		"1: LI v8.8, $7",
		"1: MR %r9.8, v8.8",
		"1: LI v9.8, $8",
		"1: MR %r10.8, v9.8",
		"1: BL $g call, {gpr=8 fpr=0 psa=80}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};

	/* Doublewords 8 and 9 are at 32 + 64 and 32 + 72 from the stack pointer, stored first; the area is 80 bytes. */
	expect_function("call with ten arguments", ir, expected);
}

/* Checks a call with no prototype and a variadic call: a double takes the floating register and its doubleword, or only the doubleword. */
static void
test_float_argument_modes(void)
{
	static const char *const ir_unprototyped[] = {
		"declare func $g",
		"func $f global (f64 v1) -> void {",
		"b0:",
		"  call.void $g(f64 v1) unprototyped",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_unprototyped[] = {
		"0: FMR v0.8, %f1.8",
		"0: B b1",
		"1: FMR %f1.8, v0.8",
		"1: STFD [s0+0].8, v0.8",
		"1: LOAD %r3.8, [s0+0].8",
		"1: BL $g call, {gpr=1 fpr=1 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_variadic[] = {
		"declare func $g",
		"func $f global (i64 v1, f64 v2, f32 v3) -> i32 {",
		"b0:",
		"  v4 = call.i32 $g(i64 v1, f64 v2, f32 v3) fixed 1 variadic",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected_variadic[] = {
		"0: MR v0.8, %r3.8",
		"0: FMR v1.8, %f1.8",
		"0: FMR v2.4, %f2.4",
		"0: B b1",
		"1: MR %r3.8, v0.8",
		"1: STFD [s0+0].8, v1.8",
		"1: LOAD %r4.8, [s0+0].8",
		"1: STFS [s0+0].4, v2.4",
		"1: LOAD %r5.4, [s0+0].4",
		"1: BL $g call, {gpr=3 fpr=0 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: MR v3.4, %r3.4",
		"1: EXTSW %r3.8, v3.4",
		"1: BLR mask=1",
		NULL
	};

	/* With no prototype the double goes to f1 and also, through a slot, to r3. */
	expect_function("unprototyped float", ir_unprototyped, expected_unprototyped);

	/* Unnamed floating arguments go to general registers only: the double in r4, the float in the low word of r5. */
	expect_function("variadic floats", ir_variadic, expected_variadic);
}

/* Checks aggregates passed by value and the results that come back as aggregates. */
static void
test_aggregate_calls(void)
{
	static const char *const ir_argument[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"declare func $take",
		"func $f global () -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $take(blk A0 v1, i32 7)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_argument[] = {
		"0: B b1",
		"1: ADDI v0.8, [s0+0].8",
		"1: LOAD %r3.8, [v0+0].8",
		"1: LOAD %r4.8, [v0+8].8",
		"1: LI v1.8, $7",
		"1: MR %r5.8, v1.8",
		"1: BL $take call, {gpr=3 fpr=0 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_result[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"declare func $make",
		"func $f global () -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.blk $make(i32 5) ret A0 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_result[] = {
		"0: B b1",
		"1: ADDI v0.8, [s0+0].8",
		"1: LI v1.8, $5",
		"1: MR %r3.8, v1.8",
		"1: BL $make call, {gpr=1 fpr=0 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: STORE [v0+0].8, %r3.8",
		"1: STORE [v0+8].8, %r4.8",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_hidden[] = {
		"agg A0 size 24 align 8",
		"declare func $make",
		"func $f global () -> void {",
		"  slot s0 size 24 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.blk $make(i32 5) ret A0 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_hidden[] = {
		"0: B b1",
		"1: ADDI v0.8, [s0+0].8",
		"1: MR %r3.8, v0.8",
		"1: LI v1.8, $5",
		"1: MR %r4.8, v1.8",
		"1: BL $make call, {gpr=2 fpr=0 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_float_result[] = {
		"agg A0 size 16 align 8 leaves 0:f64 8:f64",
		"declare func $make",
		"func $f global () -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.blk $make() ret A0 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_float_result[] = {
		"0: B b1",
		"1: ADDI v0.8, [s0+0].8",
		"1: BL $make call, {gpr=0 fpr=0 psa=0}",
		"1: NOP_AFTER_CALL",
		"1: STFD [v0+0].8, %f1.8",
		"1: STFD [v0+8].8, %f2.8",
		"1: BLR mask=0",
		NULL
	};

	/* A 16-byte argument is two loads into r3 and r4 and the integer after it is r5. */
	expect_function("aggregate argument", ir_argument, expected_argument);

	/* A 16-byte result comes back in r3 and r4 and is stored where the call says. */
	expect_function("aggregate result in registers", ir_result, expected_result);

	/* A 24-byte result is written by the callee to a buffer whose address is the hidden first argument, r3; the integer is r4. */
	expect_function("aggregate result through a pointer", ir_hidden, expected_hidden);

	/* A result of two doubles comes back in f1 and f2. */
	expect_function("aggregate result in floating registers", ir_float_result, expected_float_result);
}

/* Checks complex parameters: elements in floating registers, and elements that are in the save area one to a doubleword at its high end. */
static void
test_complex_params(void)
{
	static const char *const ir_registers[] = {
		"agg A0 size 16 align 8 complex leaves 0:f64 8:f64",
		"agg A1 size 8 align 4 complex leaves 0:f32 4:f32",
		"func $f global (blk A0 s0, blk A1 s1) -> void {",
		"  slot s0 size 16 align 8 taken",
		"  slot s1 size 8 align 4 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_registers[] = {
		"0: STFD [s0+0].8, %f1.8",
		"0: STFD [s0+8].8, %f2.8",
		"0: STFS [s1+0].4, %f3.4",
		"0: STFS [s1+4].4, %f4.4",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_area[] = {
		"agg A0 size 8 align 4 complex leaves 0:f32 4:f32",
		"func $f global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, f64 v12, f64 v13, blk A0 s0) -> void {",
		"  slot s0 size 8 align 4 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_area[] = {
		"0: FMR v0.8, %f1.8",
		"0: FMR v1.8, %f2.8",
		"0: FMR v2.8, %f3.8",
		"0: FMR v3.8, %f4.8",
		"0: FMR v4.8, %f5.8",
		"0: FMR v5.8, %f6.8",
		"0: FMR v6.8, %f7.8",
		"0: FMR v7.8, %f8.8",
		"0: FMR v8.8, %f9.8",
		"0: FMR v9.8, %f10.8",
		"0: FMR v10.8, %f11.8",
		"0: FMR v11.8, %f12.8",
		"0: FMR v12.8, %f13.8",
		"0: LOAD v13.4, [s1+108].4",
		"0: STORE [s0+0].4, v13.4",
		"0: LOAD v14.4, [s1+116].4",
		"0: STORE [s0+4].4, v14.4",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};

	/* A complex double is f1 and f2, a complex float f3 and f4. */
	expect_function("complex params in registers", ir_registers, expected_registers);

	/* After thirteen doubles the two floats of a complex float are doublewords 13 and 14 (104 and 112 of the area), each in the low word of its doubleword: 108 and 116. */
	expect_function("complex params in the save area", ir_area, expected_area);
}

/* Checks the arguments that a call puts in the save area from an aggregate, and the doublewords no argument wrote. */
static void
test_call_with_complex_in_the_save_area(void)
{
	static const char *const ir[] = {
		"agg A0 size 8 align 4 complex leaves 0:f32 4:f32",
		"declare func $g",
		"func $f global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, f64 v12, f64 v13) -> void {",
		"  slot s0 size 8 align 4 taken",
		"b0:",
		"  v14 = slotaddr s0",
		"  call.void $g(f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, f64 v12, f64 v13, blk A0 v14)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMR v0.8, %f1.8",
		"0: FMR v1.8, %f2.8",
		"0: FMR v2.8, %f3.8",
		"0: FMR v3.8, %f4.8",
		"0: FMR v4.8, %f5.8",
		"0: FMR v5.8, %f6.8",
		"0: FMR v6.8, %f7.8",
		"0: FMR v7.8, %f8.8",
		"0: FMR v8.8, %f9.8",
		"0: FMR v9.8, %f10.8",
		"0: FMR v10.8, %f11.8",
		"0: FMR v11.8, %f12.8",
		"0: FMR v12.8, %f13.8",
		"0: B b1",
		"1: ADDI v13.8, [s0+0].8",
		"1: LOAD v14.4, [v13+0].4",
		"1: STORE [%r1+140].4, v14.4",
		"1: LOAD v15.4, [v13+4].4",
		"1: STORE [%r1+148].4, v15.4",
		"1: FMR %f1.8, v0.8",
		"1: FMR %f2.8, v1.8",
		"1: FMR %f3.8, v2.8",
		"1: FMR %f4.8, v3.8",
		"1: FMR %f5.8, v4.8",
		"1: FMR %f6.8, v5.8",
		"1: FMR %f7.8, v6.8",
		"1: FMR %f8.8, v7.8",
		"1: FMR %f9.8, v8.8",
		"1: FMR %f10.8, v9.8",
		"1: FMR %f11.8, v10.8",
		"1: FMR %f12.8, v11.8",
		"1: FMR %f13.8, v12.8",
		"1: LI %r3.8, $0",
		"1: LI %r4.8, $0",
		"1: LI %r5.8, $0",
		"1: LI %r6.8, $0",
		"1: LI %r7.8, $0",
		"1: LI %r8.8, $0",
		"1: LI %r9.8, $0",
		"1: LI %r10.8, $0",
		"1: BL $g call, {gpr=8 fpr=13 psa=120}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};

	/* The two floats are doublewords 13 and 14: 32 + 104 and 32 + 112 from the stack pointer, each in its low word (+4).  The eight general registers of the first eight doublewords are skipped by the doubles, so they are zeroed.  The area is 15 doublewords. */
	expect_function("call with a complex value in the save area", ir, expected);
}

/* Checks aggregates of 12 and 3 bytes passed in registers: the 4 bytes after the first doubleword are at the high end of r4, and the 3 bytes are joined in r5 from two pieces. */
static void
test_aggregate_argument_bytes(void)
{
	static const char *const ir[] = {
		"agg A0 size 12 align 4 leaves 0:i32 4:i32 8:i32",
		"agg A1 size 3 align 1 leaves 0:i8 1:i8 2:i8",
		"declare func $take",
		"func $f global () -> void {",
		"  slot s0 size 12 align 4 taken",
		"  slot s1 size 3 align 1 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  call.void $take(blk A0 v1, blk A1 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: ADDI v0.8, [s0+0].8",
		"1: ADDI v1.8, [s1+0].8",
		"1: LOAD %r3.8, [v0+0].8",
		"1: LOAD v2.4, [v0+8].4",
		"1: RLDICR %r4.8, v2.8, $32, $31",
		"1: LOAD v3.4, [v1+0].2",
		"1: LOAD v4.4, [v1+2].1",
		"1: RLDICR v5.8, v3.8, $8, $55",
		"1: OR v6.8, v5.8, v4.8",
		"1: MR %r5.8, v6.8",
		"1: BL $take call, {gpr=3 fpr=0 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};

	expect_function("aggregate argument bytes", ir, expected);
}

/* Checks the addresses of symbols: the high half added to r2 and the low half, for an address, a load, and a copy. */
static void
test_symbols(void)
{
	static const char *const ir[] = {
		"object $g size 32 align 8 global zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $g+8",
		"  v2 = load.i64 [$g+16] align 8",
		"  v3 = copy.i64 $g+24",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: ADDIS v0.8, %r2.8, $g+8 toc",
		"1: ADDI v0.8, v0.8, $g+8 toc",
		"1: ADDIS v3.8, %r2.8, $g toc",
		"1: ADDI v3.8, v3.8, $g toc",
		"1: LOAD v1.8, [v3+16].8",
		"1: ADDIS v2.8, %r2.8, $g+24 toc",
		"1: ADDI v2.8, v2.8, $g+24 toc",
		"1: MR %r3.8, v1.8",
		"1: BLR mask=1",
		NULL
	};

	/* An address with an offset puts the offset in the relocation; a load of a symbol puts the symbol in a register and the offset in the displacement. */
	expect_function("symbol addresses", ir, expected);
}

/* Lowers the function f of the IR lines for a module that is position independent or not and may go into a shared object or not, and compares the MIR with the expected lines. */
static void
expect_pic_function(
	const char *case_name,
	const char *const *ir_lines,
	int pic,
	int shared,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	int status;

	/* The module is parsed, told how it is built, and lowered. */
	status = fixture_parse(&fx, ir_lines);
	if (status == 0) {
		fx.module.pic = pic;
		fx.module.may_be_shared = shared;
		status = fixture_lower(&fx, "f");
	}

	CHECK_I64(status, 0);
	if (status == 0) {
		check_memory_operands(&fx.out);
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

/*
 * Checks the address of a symbol in position-independent code: a symbol that may be somebody else's (no definition, or
 * an exported definition in a module that may go into a shared object) is read from its slot of the global offset table,
 * and any other symbol, or any symbol of code that is not position independent, is relative to the TOC pointer.
 *
 * Values referenced: [ELFV2] 3.7.2 (the table of contents holds the addresses of symbols that are not known at link time; addis r, r2, x@got@ha then ld r, x@got@l(r)).
 */
static void
test_p64_pic_symbol_address(void)
{
	static const char *const ir_extern[] = {
		"declare object $e",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const ir_extern_offset[] = {
		"declare object $e",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e+8",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const ir_extern_func[] = {
		"declare func $e",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const ir_global[] = {
		"object $d size 8 align 8 global zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $d",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const ir_local[] = {
		"object $d size 8 align 8 local zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $d",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const ir_hidden[] = {
		"object $d size 8 align 8 global hidden zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $d",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected_got[] = {
		"0: B b1",
		"1: ADDIS v0.8, %r2.8, $e got",
		"1: LOAD v0.8, [$e got v0+0].8",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_got_offset[] = {
		"0: B b1",
		"1: ADDIS v0.8, %r2.8, $e got",
		"1: LOAD v0.8, [$e got v0+0].8",
		"1: ADDI v0.8, v0.8, $8",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_toc_e[] = {
		"0: B b1",
		"1: ADDIS v0.8, %r2.8, $e toc",
		"1: ADDI v0.8, v0.8, $e toc",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_got_d[] = {
		"0: B b1",
		"1: ADDIS v0.8, %r2.8, $d got",
		"1: LOAD v0.8, [$d got v0+0].8",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_toc_d[] = {
		"0: B b1",
		"1: ADDIS v0.8, %r2.8, $d toc",
		"1: ADDI v0.8, v0.8, $d toc",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};

	/* An undefined data symbol, with and without an offset, and an undefined function, are in the table. */
	expect_pic_function("pic undefined data", ir_extern, 1, 0, expected_got);
	expect_pic_function("pic undefined data in a shared object", ir_extern, 1, 1, expected_got);
	expect_pic_function("pic undefined data with an offset", ir_extern_offset, 1, 0, expected_got_offset);
	expect_pic_function("pic undefined function address", ir_extern_func, 1, 0, expected_got);

	/* An exported definition is in the table when the module may go into a shared object, and relative to the TOC pointer when it may not. */
	expect_pic_function("pic exported definition, shared", ir_global, 1, 1, expected_got_d);
	expect_pic_function("pic exported definition, program", ir_global, 1, 0, expected_toc_d);

	/* A static definition and a hidden one cannot be replaced. */
	expect_pic_function("pic static definition, shared", ir_local, 1, 1, expected_toc_d);
	expect_pic_function("pic hidden definition, shared", ir_hidden, 1, 1, expected_toc_d);

	/* Code that is not position independent leaves it all to the linker. */
	expect_pic_function("no pic undefined data", ir_extern, 0, 0, expected_toc_e);
	expect_pic_function("no pic exported definition", ir_global, 0, 1, expected_toc_d);
}

/* Lowers the function f of the IR lines, for a module that may go into a shared object or not, and compares the MIR with the expected lines. */
static void
expect_tls_function(
	const char *case_name,
	const char *const *ir_lines,
	int shared,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	int status;

	/* The module is parsed, told whether it may go into a shared object, and lowered. */
	status = fixture_parse(&fx, ir_lines);
	if (status == 0) {
		fx.module.may_be_shared = shared;
		status = fixture_lower(&fx, "f");
	}

	CHECK_I64(status, 0);
	if (status == 0) {
		check_memory_operands(&fx.out);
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

/* Lowers the function f of the IR lines, for a module that may go into a shared object or not, and returns whether the machine function has calls. */
static int
tls_function_has_calls(
	const char *const *ir_lines,
	int shared)
{
	struct fixture fx;
	int has_calls;
	int status;

	/* The module is parsed, told whether it may go into a shared object, and lowered. */
	has_calls = -1;
	status = fixture_parse(&fx, ir_lines);
	if (status == 0) {
		fx.module.may_be_shared = shared;
		status = fixture_lower(&fx, "f");
	}

	CHECK_I64(status, 0);
	if (status == 0)
		has_calls = fx.out.has_calls;

	fixture_free(&fx);
	return has_calls;
}

/*
 * Checks the local-exec model: a thread-local symbol this module defines, in an object that may not go into a shared
 * object, is the thread pointer r13 plus a constant, as the high half added to r13 and then the low half.
 *
 * Values referenced: [ELFV2] 3.7.3.3 (the local-exec sequence addis r, r13, x@tprel@ha; addi r, r, x@tprel@l).
 */
static void
test_p64_tls_local_exec(void)
{
	static const char *const ir[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: ADDIS v0.8, %r13.8, $t tls_le",
		"1: ADDI v0.8, v0.8, $t tls_le",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};

	expect_tls_function("local exec", ir, 0, expected);
}

/*
 * Checks the initial-exec model: a thread-local symbol of another module has its offset in a word of the table, which
 * is read through r2 and added to the thread pointer by an add that names the symbol.
 *
 * Values referenced: [ELFV2] 3.7.3.2 (addis t, r2, x@got@tprel@ha; ld t, x@got@tprel@l(t); add r, t, x@tls).
 */
static void
test_p64_tls_initial_exec(void)
{
	static const char *const ir[] = {
		"declare object $e tls",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: ADDIS v1.8, %r2.8, $e tls_ie",
		"1: LOAD v1.8, [$e tls_ie v1+0].8",
		"1: ADD v0.8, v1.8, $e tls_ie",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};

	expect_tls_function("initial exec", ir, 0, expected);
}

/*
 * Checks the general-dynamic model: an object that may go into a shared object asks __tls_get_addr, with the pair of
 * words of the symbol in r3 and the call naming the symbol; a call has the parameter save area and the word after it.
 *
 * Values referenced: [ELFV2] 3.7.3.1 (addis r3, r2, x@got@tlsgd@ha; addi r3, r3, x@got@tlsgd@l; bl __tls_get_addr(x@tlsgd); nop).
 */
static void
test_p64_tls_general_dynamic(void)
{
	static const char *const ir[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: ADDIS %r3.8, %r2.8, $t tls_gd",
		"1: ADDI %r3.8, %r3.8, $t tls_gd",
		"1: BL $t tls_gd, {gpr=1 fpr=0 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: MR v0.8, %r3.8",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};

	expect_tls_function("general dynamic", ir, 1, expected);

	/* The function that makes the call is one that has calls, so that it keeps its return address; a function that makes none is not. */
	CHECK_I64(tls_function_has_calls(ir, 1), 1);
	CHECK_I64(tls_function_has_calls(ir, 0), 0);
}

/*
 * Checks an offset added to a thread-local address: local-exec puts it in the relocation of both halves, and the other
 * two models add it after the address is found.
 */
static void
test_p64_tls_offset(void)
{
	static const char *const local_ir[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t+8",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const local_expected[] = {
		"0: B b1",
		"1: ADDIS v0.8, %r13.8, $t+8 tls_le",
		"1: ADDI v0.8, v0.8, $t+8 tls_le",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};
	static const char *const initial_ir[] = {
		"declare object $e tls",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e+16",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const initial_expected[] = {
		"0: B b1",
		"1: ADDIS v1.8, %r2.8, $e tls_ie",
		"1: LOAD v1.8, [$e tls_ie v1+0].8",
		"1: ADD v0.8, v1.8, $e tls_ie",
		"1: ADDI v0.8, v0.8, $16",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};
	static const char *const dynamic_expected[] = {
		"0: B b1",
		"1: ADDIS %r3.8, %r2.8, $t tls_gd",
		"1: ADDI %r3.8, %r3.8, $t tls_gd",
		"1: BL $t tls_gd, {gpr=1 fpr=0 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: MR v0.8, %r3.8",
		"1: ADDI v0.8, v0.8, $8",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};

	expect_tls_function("local exec with an offset", local_ir, 0, local_expected);
	expect_tls_function("initial exec with an offset", initial_ir, 0, initial_expected);
	expect_tls_function("general dynamic with an offset", local_ir, 1, dynamic_expected);
}

/* Checks a load through a thread-local address: the address is made in a register and the load's own offset is its displacement, whether the load names the address or the symbol and an offset. */
static void
test_p64_tls_folded_load(void)
{
	static const char *const local_ir[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const local_expected[] = {
		"0: B b1",
		"1: ADDIS v0.8, %r13.8, $t tls_le",
		"1: ADDI v0.8, v0.8, $t tls_le",
		"1: LOAD v1.4, [v0+4].4",
		"1: EXTSW %r3.8, v1.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const initial_ir[] = {
		"declare object $e tls",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = load.i32 [$e+4] align 4",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const initial_expected[] = {
		"0: B b1",
		"1: ADDIS v2.8, %r2.8, $e tls_ie",
		"1: LOAD v2.8, [$e tls_ie v2+0].8",
		"1: ADD v1.8, v2.8, $e tls_ie",
		"1: LOAD v0.4, [v1+4].4",
		"1: EXTSW %r3.8, v0.4",
		"1: BLR mask=1",
		NULL
	};

	expect_tls_function("local exec load", local_ir, 0, local_expected);
	expect_tls_function("initial exec load named by the symbol", initial_ir, 0, initial_expected);
}

/* What the relocation of an instruction of a thread-local sequence is: its type, its symbol and addend, and how far after the first one of the sequence it is. */
struct tls_relocation {
	uint32_t type;
	const char *symbol;
	int64_t addend;
	uint64_t distance;
};

/*
 * Compiles the module of the IR lines to assembly text and assembles it, then compares the relocations of the code
 * (those that name the TOC base left out, which belong to the entry of the function) with the expected list, in order.
 */
static void
expect_tls_relocations(
	const char *case_name,
	const char *const *ir_lines,
	int shared,
	const struct tls_relocation *expected,
	unsigned expected_count)
{
	struct fixture fx;
	struct zc_buf text;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	uint32_t text_index;
	uint64_t first;
	unsigned count;
	size_t number;
	int status;

	status = fixture_parse(&fx, ir_lines);
	if (status != 0) {
		fixture_free(&fx);
		return;
	}

	/* Writes the assembly text of the whole module, and assembles it. */
	fx.module.may_be_shared = shared;
	zc_buf_init(&text);
	zc_obj_init(&obj, &zc_target_ppc64);
	status = cg_compile(&fx.module, 0, &text, &fx.diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		status = as_assemble("case.s", (const char *)text.data, text.length, &zc_target_ppc64, &obj, &fx.diag);
		CHECK_I64(status, 0);
	}

	/* Walks the relocations of the code in order. */
	if (status == 0) {
		text_index = zc_obj_find_section(&obj, ".text");
		CHECK(text_index != ZC_OBJ_NONE);
		section = zc_obj_section_at(&obj, text_index);
		count = 0;
		first = 0;
		for (number = 0;
		     number < section->relocs.count;
		     number++) {
			reloc = (const struct zc_obj_reloc *)zc_vec_at((struct zc_vec *)&section->relocs, number);
			symbol = zc_obj_symbol_at(&obj, reloc->symbol);
			if (strcmp(symbol->name, ".TOC.") == 0)
				continue;

			if (count == 0)
				first = reloc->offset;

			if (count < expected_count) {
				CHECK_U64(reloc->type, expected[count].type);
				CHECK_STR(symbol->name, expected[count].symbol);
				CHECK_I64(reloc->addend, expected[count].addend);
				CHECK_U64(reloc->offset - first, expected[count].distance);
			}

			count++;
		}

		/* No relocation is missing or extra. */
		if (count != expected_count)
			printf("  in case %s: %u relocations, expected %u\n", case_name, count, expected_count);

		CHECK_U64(count, expected_count);
	}

	zc_obj_free(&obj);
	zc_buf_free(&text);
	fixture_free(&fx);
}

/*
 * Checks the relocations of the three models through the assembly text: the types are those of the sequences of the
 * ABI, each at the half-word of its instruction (the instruction's offset plus 2) or at the instruction itself
 * (R_PPC64_TLS and R_PPC64_TLSGD, which have no field), and the call of the dynamic model has the marker first and the
 * branch second.
 *
 * Values referenced: [ELFV2] 3.7.3 (Tables 3.3 to 3.5, the relocations of each sequence) and 3.5.3 (the numbers).
 */
static void
test_p64_tls_relocations(void)
{
	static const char *const local_ir[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t+8",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const initial_ir[] = {
		"declare object $e tls",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const dynamic_ir[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		NULL
	};
	static const struct tls_relocation local_expected[2] = {
		{ ZC_R_PPC64_TPREL16_HA, "t", 8, 0 },
		{ ZC_R_PPC64_TPREL16_LO, "t", 8, 4 }
	};
	static const struct tls_relocation initial_expected[3] = {
		{ ZC_R_PPC64_GOT_TPREL16_HA, "e", 0, 0 },
		{ ZC_R_PPC64_GOT_TPREL16_LO_DS, "e", 0, 4 },
		{ ZC_R_PPC64_TLS, "e", 0, 6 }
	};
	static const struct tls_relocation dynamic_expected[4] = {
		{ ZC_R_PPC64_GOT_TLSGD16_HA, "t", 0, 0 },
		{ ZC_R_PPC64_GOT_TLSGD16_LO, "t", 0, 4 },
		{ ZC_R_PPC64_TLSGD, "t", 0, 6 },
		{ ZC_R_PPC64_REL24, "__tls_get_addr", 0, 6 }
	};

	expect_tls_relocations("local exec relocations", local_ir, 0, local_expected, 2);
	expect_tls_relocations("initial exec relocations", initial_ir, 0, initial_expected, 3);
	expect_tls_relocations("general dynamic relocations", dynamic_ir, 1, dynamic_expected, 4);
}

/* Checks the dynamic stack allocation, the save and the restore of the stack position. */
static void
test_stack_allocation(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = stacksave",
		"  v3 = alloca v1 align 8",
		"  stackrestore v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: MR v1.8, %r1.8",
		"1: ADDI v3.8, v0.8, $15",
		"1: RLDICR v3.8, v3.8, $0, $59",
		"1: LOAD v4.8, [%r1+0].8",
		"1: SUBF %r1.8, v3.8, %r1.8",
		"1: STORE [%r1+0].8, v4.8",
		"1: ALLOCA_ADDR v2.8",
		"1: MR %r1.8, v1.8",
		"1: MR %r3.8, v2.8",
		"1: BLR mask=1",
		NULL
	};
	static const char *const ir_constant[] = {
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = alloca 40 align 32",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected_constant[] = {
		"0: B b1",
		"1: LI v1.8, $80",
		"1: LOAD v2.8, [%r1+0].8",
		"1: SUBF %r1.8, v1.8, %r1.8",
		"1: STORE [%r1+0].8, v2.8",
		"1: ALLOCA_ADDR v0.8",
		"1: ADDI v0.8, v0.8, $31",
		"1: RLDICR v0.8, v0.8, $0, $58",
		"1: MR %r3.8, v0.8",
		"1: BLR mask=1",
		NULL
	};
	struct fixture fx;
	int status;

	/* The size plus 15 with the low four bits cleared is taken from r1, the back chain is written at the new r1, and the block is above the outgoing area. */
	expect_function("variable allocation", ir, expected);

	/* A constant size is rounded at compile time, 40 + 32 up to 80; an alignment above 16 rounds the address up. */
	expect_function("constant over-aligned allocation", ir_constant, expected_constant);

	/* The function is marked as needing a frame pointer. */
	status = fixture_parse(&fx, ir);
	if (status == 0)
		status = fixture_lower(&fx, "f");

	CHECK_I64(status, 0);
	CHECK_I64(fx.out.needs_frame_pointer, 1);
	fixture_free(&fx);
}

/* Checks va_start, va_arg and va_copy in a variadic function. */
static void
test_variable_arguments(void)
{
	static const char *const ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"func $f global (i32 v1, ...) -> i32 {",
		"  slot s0 size 8 align 8 taken",
		"  slot s1 size 8 align 8 taken",
		"  slot s2 size 16 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = slotaddr s1",
		"  v4 = slotaddr s2",
		"  vastart [v2]",
		"  v5 = vaarg.i32 [v2]",
		"  v6 = vaarg.f64 [v2]",
		"  vaarg.blk A0 [v2], [v4]",
		"  vacopy [v3], [v2]",
		"  vaend [v3]",
		"  vaend [v2]",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STORE [s3+0].8, %r3.8",
		"0: STORE [s3+8].8, %r4.8",
		"0: STORE [s3+16].8, %r5.8",
		"0: STORE [s3+24].8, %r6.8",
		"0: STORE [s3+32].8, %r7.8",
		"0: STORE [s3+40].8, %r8.8",
		"0: STORE [s3+48].8, %r9.8",
		"0: STORE [s3+56].8, %r10.8",
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: ADDI v1.8, [s0+0].8",
		"1: ADDI v2.8, [s1+0].8",
		"1: ADDI v3.8, [s2+0].8",
		"1: ADDI v6.8, [s3+8].8",
		"1: STORE [v1+0].8, v6.8",
		"1: LOAD v7.8, [v1+0].8",
		"1: LOAD v4.4, [v7+4].4",
		"1: ADDI v8.8, v7.8, $8",
		"1: STORE [v1+0].8, v8.8",
		"1: LOAD v9.8, [v1+0].8",
		"1: LFD v5.8, [v9+0].8",
		"1: ADDI v10.8, v9.8, $8",
		"1: STORE [v1+0].8, v10.8",
		"1: LOAD v11.8, [v1+0].8",
		"1: LOAD v12.8, [v11+0].8",
		"1: STORE [v3+0].8, v12.8",
		"1: LOAD v13.8, [v11+8].8",
		"1: STORE [v3+8].8, v13.8",
		"1: ADDI v14.8, v11.8, $16",
		"1: STORE [v1+0].8, v14.8",
		"1: LOAD v15.8, [v1+0].8",
		"1: STORE [v2+0].8, v15.8",
		"1: EXTSW %r3.8, v4.4",
		"1: BLR mask=1",
		NULL
	};

	/* The one named parameter is doubleword 0, so the unnamed arguments start at 8 of the area (s3, the slot of size zero). The i32 is read from the low half of its doubleword (+4); every value advances the pointer by its doublewords. */
	expect_function("variable arguments", ir, expected);
}

/* Checks floating copies and constants, and the compare that fuses with its branch. */
static void
test_float_values_and_fusion(void)
{
	static const char *const ir_float[] = {
		"func $f global (f64 v1) -> f32 {",
		"b0:",
		"  v2 = const.f32 0x3f800000",
		"  v3 = const.f64 0x3ff0000000000000",
		"  v4 = copy.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected_float[] = {
		"0: FMR v0.8, %f1.8",
		"0: B b1",
		"1: LIS v4.4, $16256",
		"1: STORE [s0+0].4, v4.4",
		"1: LFS v1.4, [s0+0].4",
		"1: LIS v5.8, $16368",
		"1: RLDICR v5.8, v5.8, $32, $31",
		"1: STORE [s0+0].8, v5.8",
		"1: LFD v2.8, [s0+0].8",
		"1: FMR v3.8, v0.8",
		"1: FMR %f1.4, v1.4",
		"1: BLR mask=4",
		NULL
	};
	static const char *const ir_fused[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.slt.i32 v1, 5",
		"  cbr v2, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected_fused[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: CMPI v0.4, $5",
		"1: BC cr0.lt, b2",
		"1: B b3",
		"2: LI v2.4, $1",
		"2: EXTSW %r3.8, v2.4",
		"2: BLR mask=1",
		"3: LI v3.4, $0",
		"3: EXTSW %r3.8, v3.4",
		"3: BLR mask=1",
		NULL
	};

	/* A float constant is its bits in a general register moved through the eight-byte slot (slot 0, made on demand). */
	expect_function("float constants", ir_float, expected_float);

	/* A comparison read once, by the branch after it, makes no value. */
	expect_function("fused compare", ir_fused, expected_fused);
}

/* Checks that a slot address read once as the address of an access is folded into it, and one read twice is not. */
static void
test_folded_slot_addresses(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  store.i64 [v2+8], v1 align 8",
		"  v3 = slotaddr s0",
		"  store.i64 [v3+0], v1 align 8",
		"  v4 = load.i64 [v3+8] align 8",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: STORE [s0+8].8, v0.8",
		"1: ADDI v2.8, [s0+0].8",
		"1: STORE [v2+0].8, v0.8",
		"1: LOAD v3.8, [v2+8].8",
		"1: MR %r3.8, v3.8",
		"1: BLR mask=1",
		NULL
	};

	expect_function("folded slot addresses", ir, expected);
}

/* Checks a variadic function whose named parameters reach into the save area: the unnamed arguments start after them. */
static void
test_variadic_with_many_named(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, i64 v9, i64 v10, ...) -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v11 = slotaddr s0",
		"  vastart [v11]",
		"  ret v10",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STORE [s1+0].8, %r3.8",
		"0: STORE [s1+8].8, %r4.8",
		"0: STORE [s1+16].8, %r5.8",
		"0: STORE [s1+24].8, %r6.8",
		"0: STORE [s1+32].8, %r7.8",
		"0: STORE [s1+40].8, %r8.8",
		"0: STORE [s1+48].8, %r9.8",
		"0: STORE [s1+56].8, %r10.8",
		"0: MR v0.8, %r3.8",
		"0: MR v1.8, %r4.8",
		"0: MR v2.8, %r5.8",
		"0: MR v3.8, %r6.8",
		"0: MR v4.8, %r7.8",
		"0: MR v5.8, %r8.8",
		"0: MR v6.8, %r9.8",
		"0: MR v7.8, %r10.8",
		"0: LOAD v8.8, [s1+64].8",
		"0: LOAD v9.8, [s1+72].8",
		"0: B b1",
		"1: ADDI v10.8, [s0+0].8",
		"1: ADDI v11.8, [s1+80].8",
		"1: STORE [v10+0].8, v11.8",
		"1: MR %r3.8, v9.8",
		"1: BLR mask=1",
		NULL
	};

	/* The ten named parameters cover ten doublewords, so the first unnamed argument is at 80 of the area. */
	expect_function("variadic with many named", ir, expected);
}

/* Checks an aggregate of 6 bytes that lies wholly in the save area: it sits at the high end of its doubleword, 2 bytes in. */
static void
test_small_aggregate_in_the_save_area(void)
{
	static const char *const ir_callee[] = {
		"agg A0 size 6 align 2 leaves 0:i16 2:i16 4:i16",
		"func $f global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, blk A0 s0) -> void {",
		"  slot s0 size 6 align 2 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_callee[] = {
		"0: MR v0.8, %r3.8",
		"0: MR v1.8, %r4.8",
		"0: MR v2.8, %r5.8",
		"0: MR v3.8, %r6.8",
		"0: MR v4.8, %r7.8",
		"0: MR v5.8, %r8.8",
		"0: MR v6.8, %r9.8",
		"0: MR v7.8, %r10.8",
		"0: LOAD v8.4, [s1+66].2",
		"0: STORE [s0+0].2, v8.4",
		"0: LOAD v9.4, [s1+68].2",
		"0: STORE [s0+2].2, v9.4",
		"0: LOAD v10.4, [s1+70].2",
		"0: STORE [s0+4].2, v10.4",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_caller[] = {
		"agg A0 size 6 align 2 leaves 0:i16 2:i16 4:i16",
		"declare func $g",
		"func $f global (i64 v1) -> void {",
		"  slot s0 size 6 align 2 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  call.void $g(i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, blk A0 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_caller[] = {
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: ADDI v1.8, [s0+0].8",
		"1: LOAD v2.4, [v1+0].2",
		"1: STORE [%r1+98].2, v2.4",
		"1: LOAD v3.4, [v1+2].2",
		"1: STORE [%r1+100].2, v3.4",
		"1: LOAD v4.4, [v1+4].2",
		"1: STORE [%r1+102].2, v4.4",
		"1: MR %r3.8, v0.8",
		"1: MR %r4.8, v0.8",
		"1: MR %r5.8, v0.8",
		"1: MR %r6.8, v0.8",
		"1: MR %r7.8, v0.8",
		"1: MR %r8.8, v0.8",
		"1: MR %r9.8, v0.8",
		"1: MR %r10.8, v0.8",
		"1: BL $g call, {gpr=8 fpr=0 psa=72}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};

	/* The ninth doubleword is at 64 of the area and the six bytes are its last six: from 66. */
	expect_function("small aggregate param in the save area", ir_callee, expected_callee);

	/* The caller stores them at 32 + 64 + 2 from the stack pointer, a halfword at a time. */
	expect_function("small aggregate argument in the save area", ir_caller, expected_caller);
}

/* Checks scalar arguments in the save area: floats at the low word or the whole doubleword, narrow integers extended to a doubleword by their signedness. */
static void
test_scalar_arguments_in_the_save_area(void)
{
	static const char *const ir_floats[] = {
		"declare func $g",
		"func $f global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, f64 v12, f64 v13, f32 v14, f64 v15) -> void {",
		"b0:",
		"  call.void $g(f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, f64 v12, f64 v13, f32 v14, f64 v15)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_floats[] = {
		"0: FMR v0.8, %f1.8",
		"0: FMR v1.8, %f2.8",
		"0: FMR v2.8, %f3.8",
		"0: FMR v3.8, %f4.8",
		"0: FMR v4.8, %f5.8",
		"0: FMR v5.8, %f6.8",
		"0: FMR v6.8, %f7.8",
		"0: FMR v7.8, %f8.8",
		"0: FMR v8.8, %f9.8",
		"0: FMR v9.8, %f10.8",
		"0: FMR v10.8, %f11.8",
		"0: FMR v11.8, %f12.8",
		"0: FMR v12.8, %f13.8",
		"0: LFS v13.4, [s0+108].4",
		"0: LFD v14.8, [s0+112].8",
		"0: B b1",
		"1: STFS [%r1+140].4, v13.4",
		"1: STFD [%r1+144].8, v14.8",
		"1: FMR %f1.8, v0.8",
		"1: FMR %f2.8, v1.8",
		"1: FMR %f3.8, v2.8",
		"1: FMR %f4.8, v3.8",
		"1: FMR %f5.8, v4.8",
		"1: FMR %f6.8, v5.8",
		"1: FMR %f7.8, v6.8",
		"1: FMR %f8.8, v7.8",
		"1: FMR %f9.8, v8.8",
		"1: FMR %f10.8, v9.8",
		"1: FMR %f11.8, v10.8",
		"1: FMR %f12.8, v11.8",
		"1: FMR %f13.8, v12.8",
		"1: LI %r3.8, $0",
		"1: LI %r4.8, $0",
		"1: LI %r5.8, $0",
		"1: LI %r6.8, $0",
		"1: LI %r7.8, $0",
		"1: LI %r8.8, $0",
		"1: LI %r9.8, $0",
		"1: LI %r10.8, $0",
		"1: BL $g call, {gpr=8 fpr=13 psa=120}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_narrow[] = {
		"declare func $g",
		"func $f global (i64 v1, i8 v2, i16 v3) -> void {",
		"b0:",
		"  call.void $g(i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i8 v2, i16 v3)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_narrow[] = {
		"0: MR v0.8, %r3.8",
		"0: MR v1.4, %r4.4",
		"0: MR v2.4, %r5.4",
		"0: B b1",
		"1: EXTSB v3.4, v1.4",
		"1: STORE [%r1+96].8, v3.8",
		"1: RLWINM v4.4, v2.4, $0, mb=16 me=31",
		"1: STORE [%r1+104].8, v4.8",
		"1: MR %r3.8, v0.8",
		"1: MR %r4.8, v0.8",
		"1: MR %r5.8, v0.8",
		"1: MR %r6.8, v0.8",
		"1: MR %r7.8, v0.8",
		"1: MR %r8.8, v0.8",
		"1: MR %r9.8, v0.8",
		"1: MR %r10.8, v0.8",
		"1: BL $g call, {gpr=8 fpr=0 psa=80}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};

	/* The float after thirteen doubles is doubleword 13 (104 of the area, its value in the low word: 108), the double doubleword 14 (112); the caller stores them at 32 more. */
	expect_function("float arguments in the save area", ir_floats, expected_floats);

	/* The byte is extended as signed, the short (marked unsigned) as unsigned, to a whole doubleword. */
	expect_function_ext("narrow arguments in the save area", ir_narrow, expected_narrow, 1U << 9);
}

/* Checks the result of a call of each integer width: a narrow result is a word register, a long one a doubleword. */
static void
test_result_widths(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = call.i8 $g()",
		"  v2 = call.i64 $g()",
		"  v3 = call.i16 $g()",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: BL $g call, {gpr=0 fpr=0 psa=0}",
		"1: NOP_AFTER_CALL",
		"1: MR v0.4, %r3.4",
		"1: BL $g call, {gpr=0 fpr=0 psa=0}",
		"1: NOP_AFTER_CALL",
		"1: MR v1.8, %r3.8",
		"1: BL $g call, {gpr=0 fpr=0 psa=0}",
		"1: NOP_AFTER_CALL",
		"1: MR v2.4, %r3.4",
		"1: MR %r3.8, v1.8",
		"1: BLR mask=1",
		NULL
	};

	expect_function("result widths", ir, expected);
}

/* Checks a complex double whose second element does not fit in a register: the first is f13, the second is a doubleword of the save area. */
static void
test_complex_split_between_register_and_area(void)
{
	static const char *const ir_callee[] = {
		"agg A0 size 16 align 8 complex leaves 0:f64 8:f64",
		"func $f global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, f64 v12, blk A0 s0) -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_callee[] = {
		"0: FMR v0.8, %f1.8",
		"0: FMR v1.8, %f2.8",
		"0: FMR v2.8, %f3.8",
		"0: FMR v3.8, %f4.8",
		"0: FMR v4.8, %f5.8",
		"0: FMR v5.8, %f6.8",
		"0: FMR v6.8, %f7.8",
		"0: FMR v7.8, %f8.8",
		"0: FMR v8.8, %f9.8",
		"0: FMR v9.8, %f10.8",
		"0: FMR v10.8, %f11.8",
		"0: FMR v11.8, %f12.8",
		"0: STFD [s0+0].8, %f13.8",
		"0: LOAD v12.8, [s1+104].8",
		"0: STORE [s0+8].8, v12.8",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_caller[] = {
		"agg A0 size 16 align 8 complex leaves 0:f64 8:f64",
		"declare func $g",
		"func $f global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, f64 v12) -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v13 = slotaddr s0",
		"  call.void $g(f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, f64 v12, blk A0 v13)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_caller[] = {
		"0: FMR v0.8, %f1.8",
		"0: FMR v1.8, %f2.8",
		"0: FMR v2.8, %f3.8",
		"0: FMR v3.8, %f4.8",
		"0: FMR v4.8, %f5.8",
		"0: FMR v5.8, %f6.8",
		"0: FMR v6.8, %f7.8",
		"0: FMR v7.8, %f8.8",
		"0: FMR v8.8, %f9.8",
		"0: FMR v9.8, %f10.8",
		"0: FMR v10.8, %f11.8",
		"0: FMR v11.8, %f12.8",
		"0: B b1",
		"1: ADDI v12.8, [s0+0].8",
		"1: LOAD v13.8, [v12+8].8",
		"1: STORE [%r1+136].8, v13.8",
		"1: FMR %f1.8, v0.8",
		"1: FMR %f2.8, v1.8",
		"1: FMR %f3.8, v2.8",
		"1: FMR %f4.8, v3.8",
		"1: FMR %f5.8, v4.8",
		"1: FMR %f6.8, v5.8",
		"1: FMR %f7.8, v6.8",
		"1: FMR %f8.8, v7.8",
		"1: FMR %f9.8, v8.8",
		"1: FMR %f10.8, v9.8",
		"1: FMR %f11.8, v10.8",
		"1: FMR %f12.8, v11.8",
		"1: LFD %f13.8, [v12+0].8",
		"1: LI %r3.8, $0",
		"1: LI %r4.8, $0",
		"1: LI %r5.8, $0",
		"1: LI %r6.8, $0",
		"1: LI %r7.8, $0",
		"1: LI %r8.8, $0",
		"1: LI %r9.8, $0",
		"1: LI %r10.8, $0",
		"1: BL $g call, {gpr=8 fpr=13 psa=112}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};

	/* After twelve doubles the real part takes f13 and the imaginary part is doubleword 13 (104 of the area). */
	expect_function("complex split, callee", ir_callee, expected_callee);
	expect_function("complex split, caller", ir_caller, expected_caller);
}

/* Checks an aggregate of 80 bytes passed by value: eight doublewords in registers and the last two in the save area, copied first. */
static void
test_large_aggregate_argument(void)
{
	static const char *const ir[] = {
		"agg A0 size 80 align 8",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 80 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: ADDI v0.8, [s0+0].8",
		"1: LOAD v1.8, [v0+64].8",
		"1: STORE [%r1+96].8, v1.8",
		"1: LOAD v2.8, [v0+72].8",
		"1: STORE [%r1+104].8, v2.8",
		"1: LOAD %r3.8, [v0+0].8",
		"1: LOAD %r4.8, [v0+8].8",
		"1: LOAD %r5.8, [v0+16].8",
		"1: LOAD %r6.8, [v0+24].8",
		"1: LOAD %r7.8, [v0+32].8",
		"1: LOAD %r8.8, [v0+40].8",
		"1: LOAD %r9.8, [v0+48].8",
		"1: LOAD %r10.8, [v0+56].8",
		"1: BL $g call, {gpr=8 fpr=0 psa=80}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};

	expect_function("large aggregate argument", ir, expected);
}

/* Checks that a slot address that something other than one access reads is not folded: a call argument, the callee, or the place of a result. */
static void
test_unfolded_slot_addresses(void)
{
	static const char *const ir_argument[] = {
		"declare func $g",
		"func $f global (i64 v1) -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  store.i64 [v2+0], v1 align 8",
		"  call.void $g(i64 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_argument[] = {
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: ADDI v1.8, [s0+0].8",
		"1: STORE [v1+0].8, v0.8",
		"1: MR %r3.8, v1.8",
		"1: BL $g call, {gpr=1 fpr=0 psa=64}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_callee[] = {
		"func $f global (i64 v1) -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  store.i64 [v2+0], v1 align 8",
		"  call.void v2()",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_callee[] = {
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: ADDI v1.8, [s0+0].8",
		"1: STORE [v1+0].8, v0.8",
		"1: STORE [%r1+24].8, %r2.8",
		"1: MR %r12.8, v1.8",
		"1: MTCTR %r12.8",
		"1: BCTRL {gpr=0 fpr=0 psa=0}",
		"1: TOC_RESTORE",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_result[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"declare func $make",
		"func $f global (i64 v1) -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  store.i64 [v2+0], v1 align 8",
		"  call.blk $make() ret A0 [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_result[] = {
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: ADDI v1.8, [s0+0].8",
		"1: STORE [v1+0].8, v0.8",
		"1: BL $make call, {gpr=0 fpr=0 psa=0}",
		"1: NOP_AFTER_CALL",
		"1: STORE [v1+0].8, %r3.8",
		"1: STORE [v1+8].8, %r4.8",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_twice[] = {
		"func $f global (i64 v1) -> void {",
		"  slot s0 size 8 align 8 taken",
		"  slot s1 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  store.i64 [v2+0], v1 align 8",
		"  v2 = slotaddr s1",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_twice[] = {
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: ADDI v1.8, [s0+0].8",
		"1: STORE [v1+0].8, v0.8",
		"1: ADDI v1.8, [s1+0].8",
		"1: BLR mask=0",
		NULL
	};

	expect_function("slot address as an argument", ir_argument, expected_argument);
	expect_function("slot address as the callee", ir_callee, expected_callee);
	expect_function("slot address as the result place", ir_result, expected_result);

	/* A register defined twice is not one slot address. */
	expect_function("slot address defined twice", ir_twice, expected_twice);
}

/* Checks the fill and the copy of a block of memory at a slot address that folds. */
static void
test_folded_block_operations(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> void {",
		"  slot s0 size 8 align 8 taken",
		"  slot s1 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  memset [v2], 0 size 8 align 8",
		"  v3 = slotaddr s1",
		"  memcpy [v3], [v1] size 8 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: LI v3.8, $0",
		"1: STORE [s0+0].8, v3.8",
		"1: LOAD v4.8, [v0+0].8",
		"1: STORE [s1+0].8, v4.8",
		"1: BLR mask=0",
		NULL
	};

	expect_function("folded fill and copy", ir, expected);
}

/* Checks va_arg of the kinds the first test leaves out: a float, an aggregate aligned to 16 bytes, one of 12 bytes, and complex values. */
static void
test_variable_argument_kinds(void)
{
	static const char *const ir[] = {
		"agg A0 size 16 align 16 leaves 0:i64 8:i64",
		"agg A1 size 12 align 4 leaves 0:i32 4:i32 8:i32",
		"agg A2 size 8 align 4 complex leaves 0:f32 4:f32",
		"agg A3 size 16 align 8 complex leaves 0:f64 8:f64",
		"func $f global (i64 v1, ...) -> void {",
		"  slot s0 size 8 align 8 taken",
		"  slot s1 size 16 align 16 taken",
		"  slot s2 size 12 align 4 taken",
		"  slot s3 size 8 align 4 taken",
		"  slot s4 size 16 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = slotaddr s1",
		"  v4 = slotaddr s2",
		"  v5 = slotaddr s3",
		"  v6 = slotaddr s4",
		"  v7 = vaarg.f32 [v2]",
		"  vaarg.blk A0 [v2], [v3]",
		"  vaarg.blk A1 [v2], [v4]",
		"  vaarg.blk A2 [v2], [v5]",
		"  vaarg.blk A3 [v2], [v6]",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STORE [s5+0].8, %r3.8",
		"0: STORE [s5+8].8, %r4.8",
		"0: STORE [s5+16].8, %r5.8",
		"0: STORE [s5+24].8, %r6.8",
		"0: STORE [s5+32].8, %r7.8",
		"0: STORE [s5+40].8, %r8.8",
		"0: STORE [s5+48].8, %r9.8",
		"0: STORE [s5+56].8, %r10.8",
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: ADDI v1.8, [s0+0].8",
		"1: ADDI v2.8, [s1+0].8",
		"1: ADDI v3.8, [s2+0].8",
		"1: ADDI v4.8, [s3+0].8",
		"1: ADDI v5.8, [s4+0].8",
		"1: LOAD v7.8, [v1+0].8",
		"1: LFD v8.8, [v7+0].8",
		"1: FRSP v6.4, v8.8",
		"1: ADDI v9.8, v7.8, $8",
		"1: STORE [v1+0].8, v9.8",
		"1: LOAD v10.8, [v1+0].8",
		"1: ADDI v11.8, v10.8, $15",
		"1: RLDICR v12.8, v11.8, $0, $59",
		"1: LOAD v13.8, [v12+0].8",
		"1: STORE [v2+0].8, v13.8",
		"1: LOAD v14.8, [v12+8].8",
		"1: STORE [v2+8].8, v14.8",
		"1: ADDI v15.8, v12.8, $16",
		"1: STORE [v1+0].8, v15.8",
		"1: LOAD v16.8, [v1+0].8",
		"1: LOAD v17.4, [v16+0].4",
		"1: STORE [v3+0].4, v17.4",
		"1: LOAD v18.4, [v16+4].4",
		"1: STORE [v3+4].4, v18.4",
		"1: LOAD v19.4, [v16+8].4",
		"1: STORE [v3+8].4, v19.4",
		"1: ADDI v20.8, v16.8, $16",
		"1: STORE [v1+0].8, v20.8",
		"1: LOAD v21.8, [v1+0].8",
		"1: LOAD v22.4, [v21+4].4",
		"1: STORE [v4+0].4, v22.4",
		"1: LOAD v23.4, [v21+12].4",
		"1: STORE [v4+4].4, v23.4",
		"1: ADDI v24.8, v21.8, $16",
		"1: STORE [v1+0].8, v24.8",
		"1: LOAD v25.8, [v1+0].8",
		"1: LOAD v26.8, [v25+0].8",
		"1: STORE [v5+0].8, v26.8",
		"1: LOAD v27.8, [v25+8].8",
		"1: STORE [v5+8].8, v27.8",
		"1: ADDI v28.8, v25.8, $16",
		"1: STORE [v1+0].8, v28.8",
		"1: BLR mask=0",
		NULL
	};

	/* A float is a double rounded.  A 16-byte-aligned aggregate starts on an even doubleword (the pointer plus 15, the low four bits cleared).  The 12-byte one takes two doublewords.  A complex float is two floats, the low word of a doubleword each (+4 and +12); a complex double is two doublewords. */
	expect_function("variable argument kinds", ir, expected);
}

/* Checks a call with thousands of arguments: the displacements of the ones in the save area outgrow 16 bits and are made in registers. */
static void
test_huge_call(void)
{
	struct zc_buf text;
	struct fixture fx;
	const struct cg_block *block;
	const struct cg_inst *inst;
	unsigned number;
	unsigned adds;
	unsigned stores;
	char line[32];
	int status;

	/* The call has 4200 constant arguments; the ones after the eighth are in the save area, from 32 + 64 on. */
	zc_buf_init(&text);
	zc_buf_puts(&text, "declare func $g\nfunc $f global () -> void {\nb0:\n  call.void $g(");
	for (number = 1;
	     number <= 4200;
	     number++) {
		if (number > 1)
			zc_buf_puts(&text, ", ");

		sprintf(line, "i64 %u", number);
		zc_buf_puts(&text, line);
	}

	zc_buf_puts(&text, ")\n  ret\n}\n");
	status = fixture_parse_text(&fx, (const char *)text.data, text.length);
	zc_buf_free(&text);
	if (status == 0)
		status = fixture_lower(&fx, "f");

	CHECK_I64(status, 0);
	if (status == 0) {
		check_memory_operands(&fx.out);

		/* The stores past 32767 go through an address made in a register: an add of the base and a constant. */
		adds = 0;
		stores = 0;
		block = cg_block_at(&fx.out, 1);
		for (number = 0;
		     number < cg_inst_count(block);
		     number++) {
			inst = cg_inst_at(block, number);
			if (inst->opcode == PPC_ADD)
				adds++;

			if (inst->opcode == PPC_STORE)
				stores++;
		}

		CHECK_U64(stores, 4192);
		CHECK_U64(adds, 4200 - 4092);
		CHECK_I64(fx.out.has_calls, 1);
	}

	fixture_free(&fx);
}

/* Checks the slots the lowering makes: the one that stands for the caller's save area has no size, the one a value passes through between register classes is a doubleword, and a function without a call is not marked as calling. */
static void
test_made_slots(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, i64 v9, f64 v10) -> f64 {",
		"b0:",
		"  v11 = const.f64 0x3ff0000000000000",
		"  ret v10",
		"}",
		NULL
	};
	struct fixture fx;
	int status;

	/* The ninth integer is in the save area (slot 0, made first); the constant needs the temporary (slot 1). */
	status = fixture_parse(&fx, ir);
	if (status == 0)
		status = fixture_lower(&fx, "f");

	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(cg_slot_count(&fx.out), 2);
		CHECK_U64(cg_slot_at(&fx.out, 0)->size, 0);
		CHECK_U64(cg_slot_at(&fx.out, 0)->align, 16);
		CHECK_U64(cg_slot_at(&fx.out, 1)->size, 8);
		CHECK_U64(cg_slot_at(&fx.out, 1)->align, 8);
		CHECK_I64(fx.out.has_calls, 0);
		CHECK_I64(fx.out.needs_frame_pointer, 0);
	}

	fixture_free(&fx);
}

/* Checks forms the lowering keeps on a plain footing: an 8-byte aggregate of alignment 1 is stored through a register (a doubleword store wants an offset known to be a multiple of 4), the floats of one go in words through slots, a slot address read in another block is not folded, and a comparison read twice is a value. */
static void
test_conservative_forms(void)
{
	static const char *const ir_unaligned[] = {
		"agg A0 size 8 align 1 leaves 0:i8 1:i8 2:i8 3:i8 4:i8 5:i8 6:i8 7:i8",
		"func $f global (blk A0 s0) -> void {",
		"  slot s0 size 8 align 1 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_unaligned[] = {
		"0: ADDI v0.8, [s0+0].8",
		"0: STORE [v0+0].8, %r3.8",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_packed_hfa[] = {
		"agg A0 size 8 align 1 leaves 0:f32 4:f32",
		"func $f global (blk A0 s0) -> void {",
		"  slot s0 size 8 align 1 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_packed_hfa[] = {
		"0: STFS [s1+0].4, %f1.4",
		"0: LOAD v0.4, [s1+0].4",
		"0: STORE [s0+0].4, v0.4",
		"0: STFS [s2+0].4, %f2.4",
		"0: LOAD v1.4, [s2+0].4",
		"0: STORE [s0+4].4, v1.4",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};
	static const char *const ir_blocks[] = {
		"func $f global (i64 v1) -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  br b1",
		"b1:",
		"  store.i64 [v2+0], v1 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_blocks[] = {
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: ADDI v1.8, [s0+0].8",
		"1: B b2",
		"2: STORE [v1+0].8, v0.8",
		"2: BLR mask=0",
		NULL
	};
	static const char *const ir_twice[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.slt.i32 v1, 5",
		"  cbr v2, b1, b2",
		"b1:",
		"  ret v2",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected_twice[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: CMPI v0.4, $5",
		"1: SETCC v1.4, cr0.lt",
		"1: CMPI v1.4, $0",
		"1: BC cr0.ne, b2",
		"1: B b3",
		"2: EXTSW %r3.8, v1.4",
		"2: BLR mask=1",
		"3: LI v2.4, $0",
		"3: EXTSW %r3.8, v2.4",
		"3: BLR mask=1",
		NULL
	};

	expect_function("aggregate of alignment 1", ir_unaligned, expected_unaligned);
	expect_function("floating aggregate of alignment 1", ir_packed_hfa, expected_packed_hfa);
	expect_function("slot address in another block", ir_blocks, expected_blocks);
	expect_function("comparison read twice", ir_twice, expected_twice);
}

/* Checks va_arg of a 4-byte aggregate (at the high end of its doubleword, copied as a word) and of a floating aggregate aligned to 16 bytes (which does not start on an even doubleword). */
static void
test_variable_argument_small_and_floating(void)
{
	static const char *const ir[] = {
		"agg A0 size 4 align 4 leaves 0:i32",
		"agg A1 size 16 align 16 leaves 0:f64 8:f64",
		"func $f global (i64 v1, ...) -> void {",
		"  slot s0 size 8 align 8 taken",
		"  slot s1 size 4 align 4 taken",
		"  slot s2 size 16 align 16 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = slotaddr s1",
		"  v4 = slotaddr s2",
		"  vaarg.blk A0 [v2], [v3]",
		"  vaarg.blk A1 [v2], [v4]",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STORE [s3+0].8, %r3.8",
		"0: STORE [s3+8].8, %r4.8",
		"0: STORE [s3+16].8, %r5.8",
		"0: STORE [s3+24].8, %r6.8",
		"0: STORE [s3+32].8, %r7.8",
		"0: STORE [s3+40].8, %r8.8",
		"0: STORE [s3+48].8, %r9.8",
		"0: STORE [s3+56].8, %r10.8",
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: ADDI v1.8, [s0+0].8",
		"1: ADDI v2.8, [s1+0].8",
		"1: ADDI v3.8, [s2+0].8",
		"1: LOAD v4.8, [v1+0].8",
		"1: LOAD v5.4, [v4+4].4",
		"1: STORE [v2+0].4, v5.4",
		"1: ADDI v6.8, v4.8, $8",
		"1: STORE [v1+0].8, v6.8",
		"1: LOAD v7.8, [v1+0].8",
		"1: LOAD v8.8, [v7+0].8",
		"1: STORE [v3+0].8, v8.8",
		"1: LOAD v9.8, [v7+8].8",
		"1: STORE [v3+8].8, v9.8",
		"1: ADDI v10.8, v7.8, $16",
		"1: STORE [v1+0].8, v10.8",
		"1: BLR mask=0",
		NULL
	};

	expect_function("variable argument small and floating", ir, expected);
}

/* Checks a direct call to a symbol with an offset: the offset is the addend of the branch. */
static void
test_call_with_offset(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global () -> void {",
		"b0:",
		"  call.void $g+8()",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: BL $g+8 call, {gpr=0 fpr=0 psa=0}",
		"1: NOP_AFTER_CALL",
		"1: BLR mask=0",
		NULL
	};

	expect_function("call with an offset", ir, expected);
}

/* Checks a complex float whose real part takes the last floating register and whose imaginary part is in a general register: it is the low word of r10, not the high end of it. */
static void
test_complex_split_between_float_and_general_register(void)
{
	static const char *const ir[] = {
		"agg A0 size 16 align 4 leaves 0:f32 4:f32 8:f32 12:f32",
		"agg A1 size 8 align 4 complex leaves 0:f32 4:f32",
		"func $f global (blk A0 s0, blk A0 s1, blk A0 s2, blk A1 s3) -> void {",
		"  slot s0 size 16 align 4 taken",
		"  slot s1 size 16 align 4 taken",
		"  slot s2 size 16 align 4 taken",
		"  slot s3 size 8 align 4 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STFS [s0+0].4, %f1.4",
		"0: STFS [s0+4].4, %f2.4",
		"0: STFS [s0+8].4, %f3.4",
		"0: STFS [s0+12].4, %f4.4",
		"0: STFS [s1+0].4, %f5.4",
		"0: STFS [s1+4].4, %f6.4",
		"0: STFS [s1+8].4, %f7.4",
		"0: STFS [s1+12].4, %f8.4",
		"0: STFS [s2+0].4, %f9.4",
		"0: STFS [s2+4].4, %f10.4",
		"0: STFS [s2+8].4, %f11.4",
		"0: STFS [s2+12].4, %f12.4",
		"0: STFS [s3+0].4, %f13.4",
		"0: STORE [s3+4].4, %r10.4",
		"0: B b1",
		"1: BLR mask=0",
		NULL
	};

	/* The three aggregates take f1 to f12 and six doublewords.  The complex float is f13 and, the floating registers being used up, doubleword 7 (r10), in its low word. */
	expect_function("complex split between float and general register", ir, expected);
}

/* Checks the form the lowering refuses: an extended floating type is reported as an error. */
static void
test_refusals(void)
{
	static const char *const ir_extended[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.f80 0x3fff:0x8000000000000000",
		"  ret",
		"}",
		NULL
	};
	static const char *const ir_frame[] = {
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = frameaddr",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const ir_return[] = {
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = retaddr",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const *const cases[3] = { ir_extended, ir_frame, ir_return };
	struct fixture fx;
	unsigned number;
	int status;

	/* Each function is parsed, lowered and found to have reported an error. */
	for (number = 0;
	     number < 3;
	     number++) {
		status = fixture_parse(&fx, cases[number]);
		if (status == 0) {
			status = fixture_lower(&fx, "f");
			CHECK_I64(status, -1);
			CHECK(fx.diag.error_count > 0);
		}

		fixture_free(&fx);
	}
}

/* The memory orders in the order of the standard's enumeration, as the IR text spells them. */
static const char *const order_names[6] = {
	"relaxed", "consume", "acquire", "release", "acq_rel", "seq_cst"
};

/*
 * The barriers the 64-bit CPU puts around an access, by memory order: lwsync where it is enough, sync for
 * sequential consistency, and isync after a reservation loop that acquires.  NULL is no barrier, and "-" an order the
 * access cannot have.  The rows are the rules of the barrier table, not a copy of the code's own table.
 */
static const char *const load_before[6] = { NULL, NULL, NULL, "-", "-", "SYNC" };
static const char *const load_after[6] = { NULL, "LWSYNC", "LWSYNC", "-", "-", "LWSYNC" };
static const char *const store_before[6] = { NULL, "-", "-", "LWSYNC", "-", "SYNC" };
static const char *const update_before[6] = { NULL, NULL, NULL, "LWSYNC", "LWSYNC", "SYNC" };
static const char *const update_after[6] = { NULL, "ISYNC", "ISYNC", NULL, "ISYNC", "ISYNC" };
static const char *const fence_barrier[6] = { NULL, "LWSYNC", "LWSYNC", "LWSYNC", "LWSYNC", "SYNC" };

/* The sizes the atomics have here: the IR type, the size of the access, the size of the register that holds it, and the move a return of it is. */
static const char *const atomic_types[4] = { "i8", "i16", "i32", "i64" };
static const unsigned atomic_bytes[4] = { 1, 2, 4, 8 };
static const unsigned atomic_register[4] = { 4, 4, 4, 8 };
static const char *const atomic_return[4] = { "EXTSB %%r3.4, v%u.4", "EXTSH %%r3.4, v%u.4", "EXTSW %%r3.8, v%u.4", "MR %%r3.8, v%u.8" };

/* The expected lines of one case, built a line at a time. */
struct line_list {
	char text[40][96];
	const char *pointer[41];
	unsigned count;
};

/* Adds one line, formatted, to a list. */
static void
line_add(
	struct line_list *list,
	const char *format,
	...)
{
	va_list arguments;

	/* The list holds a fixed number of lines; more is a mistake of the test. */
	CHECK(list->count < 40);
	if (list->count >= 40)
		return;

	va_start(arguments, format);
	vsprintf(list->text[list->count], format, arguments);
	va_end(arguments);
	list->pointer[list->count] = list->text[list->count];
	list->count++;
	list->pointer[list->count] = NULL;
}

/* Adds the line that moves a result of the size, held in the register number given, to r3 as the calling convention extends it. */
static void
line_add_return(
	struct line_list *list,
	unsigned size,
	unsigned vreg)
{
	char format[48];

	sprintf(format, "1: %s", atomic_return[size]);
	line_add(list, format, vreg);
}

/* Adds the line of a barrier named by a table, or nothing for no barrier. */
static void
line_add_barrier(
	struct line_list *list,
	unsigned block,
	const char *name)
{
	if (name != NULL)
		line_add(list, "%u: %s", block, name);
}

/* Tells whether a machine function holds an instruction of the opcode. */
static int
function_has_opcode(
	const struct cg_func *func,
	uint32_t opcode)
{
	const struct cg_block *block;
	uint32_t block_number;
	uint32_t inst_number;

	/* Looks at every instruction of every block. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			if (cg_inst_at(block, inst_number)->opcode == opcode)
				return 1;
		}
	}

	return 0;
}

/* Lowers one atomic function and compares its machine code with the expected lines; the text names the case. */
static void
expect_atomic(
	const char *name,
	const char *text,
	const struct line_list *expected)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf wanted;
	int status;

	/* Reads the module, lowers the function and compares the printed code with the lines written by hand. */
	status = fixture_parse_text(&fx, text, strlen(text));
	if (status == 0)
		status = fixture_lower(&fx, "f");

	CHECK_I64(status, 0);
	if (status == 0) {
		zc_buf_init(&actual);
		zc_buf_init(&wanted);
		print_function(&actual, &fx.module, &fx.out);
		join_lines(&wanted, expected->pointer);
		zc_buf_putc(&wanted, 0);
		compare_text(name, (const char *)actual.data, (const char *)wanted.data);
		zc_buf_free(&actual);
		zc_buf_free(&wanted);

		/* The reservation loops of this CPU are in the pseudo-instructions, never in the plain forms. */
		CHECK(!function_has_opcode(&fx.out, PPC_LWARX));
		CHECK(!function_has_opcode(&fx.out, PPC_LDARX));
	}

	fixture_free(&fx);
}

/* Checks the loads and the stores: one access of the size, with the barriers of the order. */
static void
test_p64_atomic_isel_access(void)
{
	char text[512];
	char name[64];
	struct line_list expected;
	unsigned order;
	unsigned size;

	/* A load of every size and every order it can have. */
	for (size = 0;
	     size < 4;
	     size++) {
		for (order = 0;
		     order < 6;
		     order++) {
			if (load_before[order] != NULL && load_before[order][0] == '-')
				continue;

			sprintf(text, "func $f global (i64 v1) -> %s {\nb0:\n  v2 = atomic.load.%s [v1] %s\n  ret v2\n}\n", atomic_types[size], atomic_types[size], order_names[order]);
			sprintf(name, "atomic load %s %s", atomic_types[size], order_names[order]);
			expected.count = 0;
			line_add(&expected, "0: MR v0.8, %%r3.8");
			line_add(&expected, "0: B b1");
			line_add_barrier(&expected, 1, load_before[order]);
			line_add(&expected, "1: LOAD v1.%u, [v0+0].%u", atomic_register[size], atomic_bytes[size]);
			line_add_barrier(&expected, 1, load_after[order]);

			/* A narrow result is extended to a word in r3 by the calling convention. */
			line_add_return(&expected, size, 1);
			line_add(&expected, "1: BLR mask=1");
			expect_atomic(name, text, &expected);
		}
	}

	/* A store of every size and every order it can have. */
	for (size = 0;
	     size < 4;
	     size++) {
		for (order = 0;
		     order < 6;
		     order++) {
			if (store_before[order] != NULL && store_before[order][0] == '-')
				continue;

			sprintf(text, "func $f global (i64 v1, %s v2) -> void {\nb0:\n  atomic.store.%s [v1], v2 %s\n  ret\n}\n", atomic_types[size], atomic_types[size], order_names[order]);
			sprintf(name, "atomic store %s %s", atomic_types[size], order_names[order]);
			expected.count = 0;
			line_add(&expected, "0: MR v0.8, %%r3.8");
			line_add(&expected, "0: MR v1.%u, %%r4.%u", atomic_register[size], atomic_register[size]);
			line_add(&expected, "0: B b1");
			line_add_barrier(&expected, 1, store_before[order]);
			line_add(&expected, "1: STORE [v0+0].%u, v1.%u", atomic_bytes[size], atomic_register[size]);
			line_add(&expected, "1: BLR mask=0");
			expect_atomic(name, text, &expected);
		}
	}
}

/* Checks the read-modify-writes of every size: the six operations in every order, the operation and the width in the loop's operand. */
static void
test_p64_atomic_isel_update(void)
{
	static const char *const operation_names[6] = { "xchg", "add", "sub", "and", "or", "xor" };
	char text[512];
	char name[64];
	struct line_list expected;
	unsigned operation;
	unsigned order;
	unsigned size;
	unsigned register_size;

	/* Every size of the table: a byte, a halfword, a word and a doubleword. */
	for (size = 0;
	     size < 4;
	     size++) {
		register_size = atomic_register[size];
		for (operation = 0;
		     operation < 6;
		     operation++) {
			for (order = 0;
			     order < 6;
			     order++) {
				sprintf(text, "func $f global (i64 v1, %s v2) -> %s {\nb0:\n  v3 = atomic.rmw.%s.%s [v1], v2 %s\n  ret v3\n}\n", atomic_types[size], atomic_types[size], operation_names[operation], atomic_types[size], order_names[order]);
				sprintf(name, "atomic %s %s %s", operation_names[operation], atomic_types[size], order_names[order]);

				/* The address and the operand go to r3 and r4; the loop's operand is the operation with the width above it; the old value is in r5. */
				expected.count = 0;
				line_add(&expected, "0: MR v0.8, %%r3.8");
				line_add(&expected, "0: MR v1.%u, %%r4.%u", register_size, register_size);
				line_add(&expected, "0: B b1");
				line_add(&expected, "1: MR %%r3.8, v0.8");
				line_add(&expected, "1: MR %%r4.%u, v1.%u", register_size, register_size);
				line_add_barrier(&expected, 1, update_before[order]);
				line_add(&expected, "1: ATOMIC_RMW_LOOP $%u", atomic_bytes[size] * 256 + operation);
				line_add_barrier(&expected, 1, update_after[order]);
				line_add(&expected, "1: MR v2.%u, %%r5.%u", register_size, register_size);
				line_add_return(&expected, size, 2);
				line_add(&expected, "1: BLR mask=1");
				expect_atomic(name, text, &expected);
			}
		}
	}
}

/* Checks the compare-and-exchange of every size: the expected value read into r4, the compare of the value found at the width, and the failing path that writes it back. */
static void
test_p64_atomic_isel_cmpxchg(void)
{
	char text[512];
	char name[64];
	struct line_list expected;
	unsigned order;
	unsigned size;
	unsigned register_size;

	for (size = 0;
	     size < 4;
	     size++) {
		register_size = atomic_register[size];
		for (order = 0;
		     order < 6;
		     order++) {
			sprintf(text, "func $f global (i64 v1, i64 v2, %s v3) -> i32 {\nb0:\n  v4 = cmpxchg.%s [v1], [v2], v3 %s relaxed\n  ret v4\n}\n", atomic_types[size], atomic_types[size], order_names[order]);
			sprintf(name, "cmpxchg %s %s", atomic_types[size], order_names[order]);
			expected.count = 0;
			line_add(&expected, "0: MR v0.8, %%r3.8");
			line_add(&expected, "0: MR v1.8, %%r4.8");
			line_add(&expected, "0: MR v2.%u, %%r5.%u", register_size, register_size);
			line_add(&expected, "0: B b1");
			line_add(&expected, "1: MR %%r3.8, v0.8");
			line_add(&expected, "1: LOAD %%r4.%u, [v1+0].%u", register_size, atomic_bytes[size]);
			line_add(&expected, "1: MR %%r5.%u, v2.%u", register_size, register_size);
			line_add_barrier(&expected, 1, update_before[order]);
			line_add(&expected, "1: CMPXCHG_LOOP $%u", atomic_bytes[size]);
			line_add_barrier(&expected, 1, update_after[order]);
			line_add(&expected, "1: CMP %%r6.%u, %%r4.%u", register_size, register_size);
			line_add(&expected, "1: SETCC v3.4, cr0.eq");
			line_add(&expected, "1: MR v4.%u, %%r6.%u", register_size, register_size);
			line_add(&expected, "1: BC cr0.eq, b3");
			line_add(&expected, "1: B b2");
			line_add(&expected, "2: STORE [v1+0].%u, v4.%u", atomic_bytes[size], register_size);
			line_add(&expected, "2: B b3");
			line_add(&expected, "3: EXTSW %%r3.8, v3.4");
			line_add(&expected, "3: BLR mask=1");
			expect_atomic(name, text, &expected);
		}
	}
}

/* Checks the fences: lwsync for the orders that are not sequentially consistent, sync for that one, and nothing for a relaxed fence or a signal fence. */
static void
test_p64_atomic_isel_fence(void)
{
	char text[512];
	char name[64];
	struct line_list expected;
	unsigned order;

	for (order = 0;
	     order < 6;
	     order++) {
		sprintf(text, "func $f global () -> void {\nb0:\n  fence %s\n  ret\n}\n", order_names[order]);
		sprintf(name, "fence %s", order_names[order]);
		expected.count = 0;
		line_add(&expected, "0: B b1");
		line_add_barrier(&expected, 1, fence_barrier[order]);
		line_add(&expected, "1: BLR mask=0");
		expect_atomic(name, text, &expected);
	}

	/* A signal fence orders nothing between processors. */
	sprintf(text, "func $f global () -> void {\nb0:\n  fence.signal seq_cst\n  ret\n}\n");
	expected.count = 0;
	line_add(&expected, "0: B b1");
	line_add(&expected, "1: BLR mask=0");
	expect_atomic("fence signal", text, &expected);
}

/* Tells whether a list of registers holds a register. */
static int
list_has(
	const cg_reg *list,
	cg_reg reg)
{
	unsigned number;

	/* A missing list names nothing. */
	if (list == NULL)
		return 0;

	for (number = 0;
	     list[number] != CG_REG_NONE;
	     number++) {
		if (list[number] == reg)
			return 1;
	}

	return 0;
}

/* Tells whether an allocated instruction reads a register: as an operand, as the base or index of a memory operand, or implicitly. */
static int
inst_reads(
	const struct cg_inst *inst,
	cg_reg reg)
{
	struct cg_operand_info info;
	unsigned position;

	ppc_operand_info(inst, &info);
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind == CG_OPD_REG && inst->op[position].u.reg == reg && (info.flags[position] & CG_USE) != 0)
			return 1;

		if (inst->op[position].kind == CG_OPD_MEM && (inst->op[position].u.mem.base == reg || inst->op[position].u.mem.index == reg))
			return 1;
	}

	return list_has(info.implicit_uses, reg);
}

/* Tells whether an allocated instruction writes a register: as an operand it defines, implicitly, or by destroying it. */
static int
inst_writes(
	const struct cg_inst *inst,
	cg_reg reg)
{
	struct cg_operand_info info;
	unsigned position;

	ppc_operand_info(inst, &info);
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind == CG_OPD_REG && inst->op[position].u.reg == reg && (info.flags[position] & CG_DEF) != 0)
			return 1;
	}

	if (list_has(info.implicit_defs, reg))
		return 1;

	return list_has(info.clobbers, reg);
}

/*
 * Checks that no value survives a reservation loop in a register the loop destroys.
 *
 * The registers the loop destroys are r6, r7 and r8 (r7 and r8 for the compare-and-exchange, whose r6 is the value
 * it found); a value alive across it that the allocator had put in one of them would be lost, and a read of them
 * after the loop that no instruction after it has written is such a value.
 */
static void
check_no_survivor(
	const struct cg_func *func,
	uint32_t block_number,
	uint32_t loop_number,
	const cg_reg *destroyed,
	const char *name)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	unsigned long failures_before;
	uint32_t inst_number;
	unsigned number;
	int written[3];

	block = cg_block_at(func, block_number);
	written[0] = 0;
	written[1] = 0;
	written[2] = 0;
	failures_before = check_failures;

	/* Walks what follows the loop in its block; every read of a destroyed register must come after a write of it. */
	for (inst_number = loop_number + 1;
	     inst_number < cg_inst_count(block);
	     inst_number++) {
		inst = cg_inst_at(block, inst_number);
		for (number = 0;
		     destroyed[number] != CG_REG_NONE;
		     number++) {
			if (!written[number] && inst_reads(inst, destroyed[number])) {
				printf("  in case %s: the instruction %u of the block reads a register the loop destroyed\n", name, (unsigned)inst_number);
				CHECK(0);
			}

			if (inst_writes(inst, destroyed[number]))
				written[number] = 1;
		}
	}

	CHECK(check_failures == failures_before);
}

/*
 * Writes the IR text of a function that keeps many values alive across an atomic update, so that the allocation has
 * to spill: the values are made from the value parameter, the update comes, and the values are summed afterwards.
 */
static void
make_spilling_text(
	struct zc_buf *text,
	unsigned live_count,
	const char *kind)
{
	unsigned number;

	/* The parameters, and the values that stay alive across the update. */
	zc_buf_puts(text, "func $f global (i64 v1, i32 v2) -> i32 {\nb0:\n");
	for (number = 0;
	     number < live_count;
	     number++)
		zc_buf_printf(text, "  v%u = add.i32 v2, %u\n", 3 + number, 100 + number);

	/* The update: its result is added to the sum at the end as well. */
	if (strcmp(kind, "rmw") == 0)
		zc_buf_printf(text, "  v%u = atomic.rmw.add.i32 [v1], v2 seq_cst\n", 3 + live_count);
	else
		zc_buf_printf(text, "  v%u = cmpxchg.i32 [v1], [v1], v2 seq_cst seq_cst\n", 3 + live_count);

	/* The sum of everything. */
	zc_buf_printf(text, "  v%u = add.i32 v%u, v3\n", 4 + live_count, 3 + live_count);
	for (number = 1;
	     number < live_count;
	     number++)
		zc_buf_printf(text, "  v%u = add.i32 v%u, v%u\n", 4 + live_count + number, 3 + live_count + number, 3 + number);

	zc_buf_printf(text, "  ret v%u\n}\n", 3 + live_count + live_count);
}

/*
 * Checks the reservation loops of a function that has to spill: the allocation puts nothing that is alive across
 * a loop in a register the loop destroys, and the frame comes out valid.
 */
static void
test_p64_atomic_isel_spill(void)
{
	static const char *const kinds[2] = { "rmw", "cmpxchg" };
	static const unsigned opcodes[2] = { PPC_ATOMIC_RMW_LOOP, PPC_CMPXCHG_LOOP };
	static const cg_reg update_destroyed[] = { PPC_R6, PPC_R7, PPC_R8, CG_REG_NONE };
	static const cg_reg exchange_destroyed[] = { PPC_R7, PPC_R8, CG_REG_NONE };
	const cg_reg *const destroyed[2] = { update_destroyed, exchange_destroyed };
	struct fixture fx;
	struct zc_buf text;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t slot_number;
	unsigned loops;
	unsigned spills;
	unsigned kind;
	int status;

	for (kind = 0;
	     kind < 2;
	     kind++) {
		zc_buf_init(&text);
		make_spilling_text(&text, 40, kinds[kind]);
		zc_buf_putc(&text, 0);
		status = fixture_parse_text(&fx, (const char *)text.data, strlen((const char *)text.data));
		zc_buf_free(&text);
		if (status == 0)
			status = fixture_lower(&fx, "f");

		if (status != 0) {
			fixture_free(&fx);
			continue;
		}

		/* Assigns the registers with the spills, lays out the frame and verifies the result. */
		status = cg_allocate(&fx.out, &p64_cg_target_ops, 1, &fx.diag);
		CHECK_I64(status, 0);
		if (status != 0) {
			fixture_free(&fx);
			continue;
		}

		p64_cg_target_ops.finish_frame(&fx.out);
		status = cg_verify(&fx.out, &p64_cg_target_ops, 1, &fx.diag);
		CHECK_I64(status, 0);

		/* The allocation had to spill. */
		spills = 0;
		for (slot_number = 0;
		     slot_number < cg_slot_count(&fx.out);
		     slot_number++) {
			if (cg_slot_at(&fx.out, slot_number)->is_spill)
				spills++;
		}

		CHECK(spills > 0);

		/* Finds the loop; there is one, and nothing that survives it is in a register it destroys. */
		loops = 0;
		for (block_number = 0;
		     block_number < cg_block_count(&fx.out);
		     block_number++) {
			block = cg_block_at(&fx.out, block_number);
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode != opcodes[kind])
					continue;

				loops++;
				check_no_survivor(&fx.out, block_number, inst_number, destroyed[kind], kinds[kind]);
			}
		}

		CHECK_U64(loops, 1);
		fixture_free(&fx);
	}
}

/* Checks the lowering of the atomics: accesses, read-modify-writes, compare-and-exchanges and fences. */
static void
test_p64_atomic_isel(void)
{
	test_p64_atomic_isel_access();
	test_p64_atomic_isel_update();
	test_p64_atomic_isel_cmpxchg();
	test_p64_atomic_isel_fence();
	test_p64_atomic_isel_spill();
}

/* Checks what a return reads for every mask of result registers: r3, r4 and f1 to f8. */
static void
test_return_masks(void)
{
	struct cg_operand_info info;
	struct cg_inst inst;
	cg_reg expected[11];
	unsigned count;
	unsigned mask;
	unsigned number;
	unsigned position;

	/* Every mask from none to all ten registers. */
	for (mask = 0;
	     mask < 1024;
	     mask++) {
		memset(&inst, 0, sizeof(inst));
		inst.opcode = PPC_BLR;
		inst.operand_count = 1;
		inst.op[0] = cg_opd_imm((int64_t)mask, 8);

		/* The list written by hand from the meaning of the bits: bit 0 is r3, bit 1 is r4, bit 2 + n is f(1 + n). */
		count = 0;
		if ((mask & 1U) != 0)
			expected[count++] = PPC_R3;

		if ((mask & 2U) != 0)
			expected[count++] = PPC_R4;

		for (number = 0;
		     number < 8;
		     number++) {
			if ((mask & (4U << number)) != 0)
				expected[count++] = (cg_reg)(PPC_F0 + 1 + number);
		}

		expected[count] = CG_REG_NONE;
		ppc_operand_info(&inst, &info);
		CHECK(info.is_terminator);
		for (position = 0;
		     position <= count;
		     position++)
			CHECK_U64(info.implicit_uses[position], expected[position]);
	}
}

/* A small generator of numbers for the signature tests (xorshift64). */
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
	return value;
}

/* The kinds of parameter the signature tests pick from. */
#define KIND_COUNT	14U

/* The text of the aggregate layouts the signature tests use (A0 to A7). */
static const char *const signature_aggregates[] = {
	"agg A0 size 16 align 8 leaves 0:i64 8:i64",
	"agg A1 size 12 align 4 leaves 0:i32 4:i32 8:i32",
	"agg A2 size 3 align 1 leaves 0:i8 1:i8 2:i8",
	"agg A3 size 16 align 8 leaves 0:f64 8:f64",
	"agg A4 size 16 align 4 leaves 0:f32 4:f32 8:f32 12:f32",
	"agg A5 size 80 align 8",
	"agg A6 size 16 align 8 complex leaves 0:f64 8:f64",
	"agg A7 size 8 align 4 complex leaves 0:f32 4:f32",
	NULL
};

/* The sizes of the aggregates above, for the slots. */
static const unsigned signature_sizes[8] = { 16, 12, 3, 16, 16, 80, 16, 8 };

/* The alignments of the aggregates above. */
static const unsigned signature_aligns[8] = { 8, 4, 1, 8, 4, 8, 8, 4 };

/* The text of one scalar parameter or argument kind: kinds 0 to 5 are scalars, 6 to 13 are the aggregates A0 to A7. */
static const char *const scalar_types[6] = { "i8", "i16", "i32", "i64", "f32", "f64" };

/* Writes the parameter list of the generated functions: scalars are v1, v2, ... in order and the aggregates are in slots s0, s1, ... in order. */
static void
put_parameters(
	struct zc_buf *text,
	const unsigned *kinds,
	unsigned count)
{
	char line[64];
	unsigned number;
	unsigned scalar_number;
	unsigned slot_number;

	scalar_number = 0;
	slot_number = 0;
	for (number = 0;
	     number < count;
	     number++) {
		if (number > 0)
			zc_buf_puts(text, ", ");

		if (kinds[number] < 6) {
			scalar_number++;
			sprintf(line, "%s v%u", scalar_types[kinds[number]], scalar_number);
		} else {
			sprintf(line, "blk A%u s%u", kinds[number] - 6, slot_number);
			slot_number++;
		}

		zc_buf_puts(text, line);
	}
}

/* Writes the slots of the aggregate parameters of the generated functions. */
static void
put_slots(
	struct zc_buf *text,
	const unsigned *kinds,
	unsigned count)
{
	char line[96];
	unsigned number;
	unsigned slot_number;

	slot_number = 0;
	for (number = 0;
	     number < count;
	     number++) {
		if (kinds[number] >= 6) {
			sprintf(line, "  slot s%u size %u align %u taken\n", slot_number, signature_sizes[kinds[number] - 6], signature_aligns[kinds[number] - 6]);
			zc_buf_puts(text, line);
			slot_number++;
		}
	}
}

/* Notes in defined every physical register an instruction writes. */
static void
note_definitions(
	const struct cg_inst *inst,
	unsigned char *defined)
{
	struct cg_operand_info info;
	unsigned position;

	/* The register operands the instruction defines, and the registers it defines without naming them. */
	ppc_operand_info(inst, &info);
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind == CG_OPD_REG && (info.flags[position] & CG_DEF) != 0 && inst->op[position].u.reg < CG_VREG_BASE)
			defined[inst->op[position].u.reg] = 1;
	}

	for (position = 0;
	     info.implicit_defs != NULL && info.implicit_defs[position] != CG_REG_NONE;
	     position++)
		defined[info.implicit_defs[position]] = 1;
}

/* Notes in first_access, for every physical register the instruction touches that was untouched, whether it is read (1) or written (2). */
static void
note_first_access(
	const struct cg_inst *inst,
	unsigned char *first_access)
{
	struct cg_operand_info info;
	unsigned position;
	cg_reg reg;

	/* Reads come first: an instruction reads its sources before it writes its destination. */
	ppc_operand_info(inst, &info);
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		reg = CG_REG_NONE;
		if (inst->op[position].kind == CG_OPD_REG && (info.flags[position] & CG_USE) != 0)
			reg = inst->op[position].u.reg;
		else if (inst->op[position].kind == CG_OPD_MEM)
			reg = inst->op[position].u.mem.base;

		if (reg != CG_REG_NONE && reg < CG_VREG_BASE && first_access[reg] == 0)
			first_access[reg] = 1;
	}

	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind == CG_OPD_REG && (info.flags[position] & CG_DEF) != 0 && inst->op[position].u.reg < CG_VREG_BASE && first_access[inst->op[position].u.reg] == 0)
			first_access[inst->op[position].u.reg] = 2;
	}
}

/*
 * Checks one generated signature: a callee with the parameters and a caller
 * that forwards its own parameters to it.  The caller must write every
 * register its call reads before the call, the call must name the registers
 * and the save area the layout asks for, and the callee must read at its entry
 * every register the layout puts a parameter in, before it writes it.
 */
static void
check_signature(
	uint64_t seed,
	int unprototyped)
{
	struct zc_buf text;
	struct fixture fx;
	struct zc_arena arena;
	struct p64_call_layout layout;
	struct p64_call_layout callee_layout;
	struct cg_operand_info info;
	const struct ir_func *callee;
	const struct ir_param *param;
	const struct cg_block *machine_block;
	const struct cg_inst *inst;
	const struct cg_inst *call;
	enum ir_type types[16];
	const struct ir_agg *aggs[16];
	unsigned char defined[PPC_REG_LIMIT];
	unsigned char first_access[PPC_REG_LIMIT];
	uint64_t state;
	unsigned kinds[16];
	unsigned count;
	unsigned number;
	unsigned scalar_number;
	unsigned slot_number;
	unsigned part_number;
	unsigned position;
	unsigned inst_number;
	unsigned long packed;
	unsigned long failures_before;
	unsigned reg;
	int status;
	int is_fpr;
	int used;
	char line[96];

	/* A signature of one to twelve parameters, scalars more often than aggregates. */
	state = (seed + 1) * 2654435761U + 12345U;
	for (number = 0;
	     number < 4;
	     number++)
		next_random(&state);

	count = 1 + (unsigned)(next_random(&state) % 12);
	for (number = 0;
	     number < count;
	     number++) {
		kinds[number] = (unsigned)(next_random(&state) % KIND_COUNT);
		if (kinds[number] >= 6 && (next_random(&state) % 3) != 0)
			kinds[number] = (unsigned)(next_random(&state) % 6);
	}

	/* The text: the aggregate layouts, the callee, and the caller that forwards every parameter (the aggregates by the address of their slot). */
	zc_buf_init(&text);
	for (number = 0;
	     signature_aggregates[number] != NULL;
	     number++) {
		zc_buf_puts(&text, signature_aggregates[number]);
		zc_buf_putc(&text, '\n');
	}

	zc_buf_puts(&text, "func $callee global (");
	put_parameters(&text, kinds, count);
	zc_buf_puts(&text, ") -> void {\n");
	put_slots(&text, kinds, count);
	zc_buf_puts(&text, "b0:\n  ret\n}\nfunc $f global (");
	put_parameters(&text, kinds, count);
	zc_buf_puts(&text, ") -> void {\n");
	put_slots(&text, kinds, count);
	zc_buf_puts(&text, "b0:\n");
	scalar_number = 0;
	for (number = 0;
	     number < count;
	     number++) {
		if (kinds[number] < 6)
			scalar_number++;
	}

	slot_number = scalar_number;
	for (number = 0;
	     number < count;
	     number++) {
		if (kinds[number] >= 6) {
			slot_number++;
			sprintf(line, "  v%u = slotaddr s%u\n", slot_number, slot_number - scalar_number - 1);
			zc_buf_puts(&text, line);
		}
	}

	zc_buf_puts(&text, "  call.void $callee(");
	scalar_number = 0;
	slot_number = 0;
	for (number = 0;
	     number < count;
	     number++) {
		if (kinds[number] < 6)
			slot_number++;
	}

	for (number = 0;
	     number < count;
	     number++) {
		if (number > 0)
			zc_buf_puts(&text, ", ");

		if (kinds[number] < 6) {
			scalar_number++;
			sprintf(line, "%s v%u", scalar_types[kinds[number]], scalar_number);
		} else {
			slot_number++;
			sprintf(line, "blk A%u v%u", kinds[number] - 6, slot_number);
		}

		zc_buf_puts(&text, line);
	}

	zc_buf_puts(&text, ")");
	if (unprototyped)
		zc_buf_puts(&text, " unprototyped");

	zc_buf_puts(&text, "\n  ret\n}\n");
	status = fixture_parse_text(&fx, (const char *)text.data, text.length);
	zc_buf_putc(&text, 0);
	failures_before = check_failures;
	if (status != 0) {
		printf("  signature text:\n%s", (const char *)text.data);
		zc_buf_free(&text);
		fixture_free(&fx);
		return;
	}

	/* The layout of the callee's parameters is the oracle of the registers (the layout is tested alone). */
	zc_arena_init(&arena, 0);
	callee = ir_symbol_at(&fx.module, ir_symbol_find(&fx.module, "callee"))->func;
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(callee, number);
		types[number] = param->type;
		aggs[number] = param->agg;
	}

	p64_layout_call(count, types, aggs, count, 0, IR_VOID, NULL, &arena, &callee_layout);
	p64_layout_call(count, types, aggs, count, unprototyped, IR_VOID, NULL, &arena, &layout);

	/* The callee: the entry block reads each register the layout puts a parameter in, before any write to it. */
	status = fixture_lower(&fx, "callee");
	CHECK_I64(status, 0);
	if (status == 0) {
		check_memory_operands(&fx.out);
		memset(first_access, 0, sizeof(first_access));
		machine_block = cg_block_at(&fx.out, 0);
		for (inst_number = 0;
		     inst_number < cg_inst_count(machine_block);
		     inst_number++)
			note_first_access(cg_inst_at(machine_block, inst_number), first_access);

		for (number = 0;
		     number < count;
		     number++) {
			for (part_number = 0;
			     part_number < callee_layout.args[number].part_count;
			     part_number++) {
				reg = callee_layout.args[number].parts[part_number].reg;
				if (callee_layout.args[number].parts[part_number].is_fpr)
					reg += PPC_F0;

				CHECK_U64(first_access[reg], 1);
			}
		}
	}

	/* The caller: every register the call reads is written before it, every register of the layout is read, and the packed operand is the layout's. */
	status = fixture_lower(&fx, "f");
	CHECK_I64(status, 0);
	if (status == 0) {
		check_memory_operands(&fx.out);
		memset(defined, 0, sizeof(defined));
		machine_block = cg_block_at(&fx.out, 1);
		call = NULL;
		for (inst_number = 0;
		     inst_number < cg_inst_count(machine_block);
		     inst_number++) {
			inst = cg_inst_at(machine_block, inst_number);
			/* A call of memcpy that copies a large tail into the save area comes first and is not the call under test. */
			if (inst->opcode == PPC_BL && inst->op[0].u.sym.symbol - 1 == ir_symbol_find(&fx.module, "callee")) {
				call = inst;
				break;
			}

			note_definitions(inst, defined);
		}

		CHECK(call != NULL);
		if (call != NULL) {
			ppc_operand_info(call, &info);
			for (position = 0;
			     info.implicit_uses[position] != CG_REG_NONE;
			     position++)
				CHECK(defined[info.implicit_uses[position]]);

			packed = (unsigned long)call->op[1].u.imm;
			CHECK_U64(packed & 15UL, layout.gpr_used);
			CHECK_U64((packed >> 4) & 15UL, layout.fpr_used);
			CHECK_U64(packed >> 8, layout.psa_bytes);

			for (number = 0;
			     number < count;
			     number++) {
				for (part_number = 0;
				     part_number < callee_layout.args[number].part_count;
				     part_number++) {
					is_fpr = callee_layout.args[number].parts[part_number].is_fpr;
					reg = callee_layout.args[number].parts[part_number].reg;
					if (is_fpr)
						reg += PPC_F0;

					used = 0;
					for (position = 0;
					     info.implicit_uses[position] != CG_REG_NONE;
					     position++) {
						if (info.implicit_uses[position] == reg)
							used = 1;
					}

					CHECK(used);
				}
			}
		}
	}

	zc_arena_free(&arena);
	fixture_free(&fx);

	/* A signature that failed is shown whole. */
	if (check_failures != failures_before)
		printf("  in the signature (seed %lu, %s):\n%s", (unsigned long)seed, unprototyped ? "no prototype" : "prototyped", (const char *)text.data);

	zc_buf_free(&text);
}

/* Checks many generated signatures, with and without a prototype. */
static void
test_generated_signatures(void)
{
	unsigned seed;

	/* Each seed makes one signature, called as a prototyped function and then with no prototype. */
	for (seed = 1;
	     seed <= 400;
	     seed++) {
		check_signature(seed, 0);
		check_signature(seed, 1);
	}
}

/*
 * The simulated machine of the run tests: the registers by hardware number
 * (the virtual registers of an unallocated function after them), cr0, the
 * doubleword and floating registers, and a memory of 256 KiB at an address
 * above 4 GiB (so that a pointer truncated to 32 bits is caught).
 *
 * It is written from the descriptions of the instructions in the PowerPC
 * books and from the call rules of the ELF V2 ABI.  r1 starts at the frame of
 * the function, whose back chain holds the stack pointer of its caller; the
 * save area of the caller is 32 bytes above that caller's stack pointer, and
 * the slot of size zero that stands for it has that address.  r2 holds the
 * TOC pointer and symbols have addresses around it, so that the
 * TOC-relative address of a symbol is negative for some and positive for
 * others.  A call (a bl, or a bctrl) records the argument registers, the
 * floating registers and the doublewords of the parameter area it was made
 * with, then does what a callee may do: it destroys every volatile register,
 * the link word and the home of r3 to r10 in the save area, and gives the
 * results the test chose.  A call through a pointer ends in another module,
 * so r2 comes back as that module's TOC pointer; a direct call does the
 * same when the machine plays a PLT stub (the stub saves r2 in the TOC
 * word, and the nop after the call, rewritten by the linker to load r2 from
 * there, restores it).  A call must be followed at once by its nop, and a
 * call through a pointer by the restore of r2.  After the function returns
 * the stack pointer, r2, the TOC word's neighbours and every callee-saved
 * register must be as they were at the start.
 */

/* A 64-bit number from its two halves (C90 has no 64-bit constants). */
#define Q(high, low)	((((uint64_t)(high)) << 32) | (uint64_t)(low))

/* The address of the first byte of the memory and the places in it. */
#define SIM_BASE		Q(1, 0x00100000U)
#define SIM_SIZE		0x40000UL
#define SIM_DATA		(SIM_BASE + 0x0000U)
#define SIM_SYMBOLS		(SIM_BASE + 0x4000U)
#define SIM_SYMBOL_SPACING	0x400U
#define SIM_SLOTS		(SIM_BASE + 0xc000U)
#define SIM_SLOT_SPACING	0x800U
#define SIM_CALLER		(SIM_BASE + 0x14000U)
#define SIM_FRAME		(SIM_BASE + 0x2c000U)

/*
 * The thread-local block of the simulated thread, and the thread pointer r13, which is 0x7000 bytes past the start of
 * the block (variant I).  The variable of a symbol is at a distance from the start of the block that the symbol's
 * number gives, its word of the table is a distance from the TOC pointer that the number gives (the offset of the
 * variable from the thread pointer, which the linker would have put there), and its pair of words for the dynamic
 * model is another distance (the module number 1 and the distance from the start of the block).  The distances are
 * chosen so that the low half of the second and the third is negative, and the high half is adjusted for it.
 */
#define SIM_TLS_BLOCK		(SIM_BASE + 0x34000U)
#define SIM_TLS_BIAS		0x7000U
#define SIM_THREAD_POINTER	(SIM_TLS_BLOCK + SIM_TLS_BIAS)
#define SIM_TLS_WORD_DISTANCE	0x8008U
#define SIM_TLS_PAIR_DISTANCE	0x8100U

/* The TOC pointer of the function under test and of the module the calls through a pointer reach. */
#define SIM_TOC			(SIM_SYMBOLS + 0x4000U)
#define SIM_FOREIGN_TOC		Q(0x7000, 0x12340000U)

/* What the callee-saved registers and the TOC word hold at the start. */
#define SIM_CANARY		Q(0xca11ab1eU, 0x00000000U)

/* The most instructions one run executes, and the most calls it records. */
#define SIM_RUN_LIMIT		400000UL
#define SIM_CALL_LIMIT		4U

/* What one call of a function outside the function under test saw. */
struct sim_call {
	uint64_t gpr[8];
	uint64_t fpr[13];
	uint64_t psa[32];
	uint64_t target;
	uint64_t r1;
	uint64_t r2;
	uint64_t r12;
	uint64_t ctr;
	uint64_t toc_word;
	int indirect;
};

/* The state of one run. */
struct sim {
	uint64_t *regs;
	uint64_t *fregs;
	size_t reg_count;
	int lt;
	int gt;
	int eq;
	uint64_t toc;
	int plt;
	int expect;
	int stub_active;
	const struct ir_module *module;
	const struct cg_func *func;
	struct sim_call calls[SIM_CALL_LIMIT];
	unsigned call_count;
	uint64_t result_gpr[2];
	uint64_t result_fpr[8];
	int interfere;			/* the next compare-and-exchange loop finds the object changed (by another thread) by 100 */
	char error[160];
	uint8_t memory[SIM_SIZE];
};

/* The machine every run uses; it is large, so it is not on the stack. */
static struct sim the_sim;

/* The kinds of case the run tests count, for the report at the end. */
enum sim_kind {
	SIM_COUNT_DIRECT,
	SIM_COUNT_INDIRECT,
	SIM_COUNT_FLOAT,
	SIM_COUNT_AGGREGATE,
	SIM_COUNT_RETURN,
	SIM_COUNT_TOC,
	SIM_COUNT_VARIADIC,
	SIM_COUNT_LONG,
	SIM_COUNT_RANDOM,
	SIM_COUNT_KINDS
};

/* How many cases of each kind ran. */
static unsigned long sim_counts[SIM_COUNT_KINDS];

/* Writes a 64-bit value as hexadecimal text. */
static void
sim_hex(
	char *text,
	uint64_t value)
{
	sprintf(text, "0x%lx%08lx", (unsigned long)(value >> 32), (unsigned long)(value & 0xffffffffU));
}

/* Checks a value against the expected one, naming the case and the item. */
static void
sim_check(
	const char *name,
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	char text[2][24];

	if (actual != expected) {
		sim_hex(text[0], actual);
		sim_hex(text[1], expected);
		printf("  in case %s: %s is %s, expected %s\n", name, what, text[0], text[1]);
	}

	CHECK_U64(actual, expected);
}

/* Checks the bits of a value under a mask. */
static void
sim_check_masked(
	const char *name,
	const char *what,
	uint64_t actual,
	uint64_t expected,
	uint64_t mask)
{
	sim_check(name, what, actual & mask, expected & mask);
}

/* The bits of a double and of a float widened to a double (what a floating register holds). */
static uint64_t
sim_double_bits(
	double value)
{
	uint64_t bits;

	memcpy(&bits, &value, 8);
	return bits;
}

/* The double of the bits. */
static double
sim_bits_double(
	uint64_t bits)
{
	double value;

	memcpy(&value, &bits, 8);
	return value;
}

/* The bits of a float. */
static uint32_t
sim_float_bits(
	float value)
{
	uint32_t bits;

	memcpy(&bits, &value, 4);
	return bits;
}

/* The float of the bits. */
static float
sim_bits_float(
	uint32_t bits)
{
	float value;

	memcpy(&value, &bits, 4);
	return value;
}

/* Sign-extends the low bits of a value. */
static int64_t
sim_sext(
	uint64_t value,
	unsigned bits)
{
	uint64_t low;

	low = bits >= 64 ? value : (value & (((uint64_t)1 << bits) - 1));
	if (bits < 64 && (low & ((uint64_t)1 << (bits - 1))) != 0)
		return (int64_t)low - (int64_t)((uint64_t)1 << bits);

	/* Succeeded: the value as it is. */
	return (int64_t)low;
}

/* Returns the index in the memory of an address and size, or -1 when it is outside. */
static long
sim_index(
	uint64_t address,
	unsigned long size)
{
	if (address < SIM_BASE || address + size > SIM_BASE + SIM_SIZE)
		return -1;

	/* Succeeded: the offset. */
	return (long)(address - SIM_BASE);
}

/* Reads size bytes at an address, big endian. */
static uint64_t
sim_read(
	struct sim *m,
	uint64_t address,
	unsigned size)
{
	uint64_t value;
	long index;
	unsigned number;

	index = sim_index(address, size);
	if (index < 0) {
		sprintf(m->error, "load outside the memory at 0x%lx", (unsigned long)address);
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
sim_write(
	struct sim *m,
	uint64_t address,
	unsigned size,
	uint64_t value)
{
	long index;
	unsigned number;

	index = sim_index(address, size);
	if (index < 0) {
		sprintf(m->error, "store outside the memory at 0x%lx", (unsigned long)address);
		return;
	}

	for (number = 0;
	     number < size;
	     number++)
		m->memory[index + (long)number] = (uint8_t)(value >> (8 * (size - 1 - number)));
}

/* Reads a general register. */
static uint64_t
sim_reg_get(
	const struct sim *m,
	cg_reg reg)
{
	if (reg >= m->reg_count)
		return 0;

	/* Succeeded: the value. */
	return m->regs[reg];
}

/* Writes a general register. */
static void
sim_reg_put(
	struct sim *m,
	cg_reg reg,
	uint64_t value)
{
	if (reg >= m->reg_count) {
		strcpy(m->error, "register out of range");
		return;
	}

	m->regs[reg] = value;
}

/* Returns the value of a register or immediate operand. */
static uint64_t
sim_opd_get(
	const struct sim *m,
	const struct cg_inst *inst,
	unsigned position)
{
	if (inst->op[position].kind == CG_OPD_REG)
		return sim_reg_get(m, inst->op[position].u.reg);

	/* Succeeded: an immediate. */
	return (uint64_t)inst->op[position].u.imm;
}

/* Returns the address of a frame slot: the slot of size zero is the save area of the caller, the others have a place each. */
static uint64_t
sim_slot_address(
	const struct sim *m,
	int32_t slot)
{
	if (cg_slot_at(m->func, (uint32_t)slot)->size == 0)
		return SIM_CALLER + 32;

	/* Succeeded: the place of the slot. */
	return SIM_SLOTS + (uint64_t)SIM_SLOT_SPACING * (uint64_t)slot;
}

/* Returns the distance of the variable of a thread-local symbol from the start of the thread-local block. */
static int64_t
sim_tls_block_offset(
	uint32_t symbol)
{
	return 0x20 + 0x100 * (int64_t)(symbol - 1);
}

/*
 * Returns the 32-bit value whose high and low halves a symbol reference makes: the distance from the TOC pointer for
 * a data symbol, the distance from the thread pointer (and the addend) for local-exec, the distance of the symbol's
 * word of the table from the TOC pointer for initial-exec, and the distance of its pair of words for general-dynamic.
 */
static int64_t
sim_symbol_value(
	uint32_t symbol,
	int64_t addend,
	enum cg_sym_ref ref)
{
	/* A thread-local reference is by its model. */
	if (ref == CG_REF_TLS_LE)
		return sim_tls_block_offset(symbol) - (int64_t)SIM_TLS_BIAS + addend;

	if (ref == CG_REF_TLS_IE)
		return (int64_t)SIM_TLS_WORD_DISTANCE + 8 * (int64_t)(symbol - 1);

	if (ref == CG_REF_TLS_GD)
		return (int64_t)SIM_TLS_PAIR_DISTANCE + 16 * (int64_t)(symbol - 1);

	/* Any other symbol is a distance from the TOC pointer. */
	return (int64_t)(SIM_SYMBOLS + (uint64_t)SIM_SYMBOL_SPACING * (uint64_t)(symbol - 1) + (uint64_t)addend - SIM_TOC);
}

/* Returns the effective address of a memory operand. */
static uint64_t
sim_effective_address(
	struct sim *m,
	const struct cg_operand *operand)
{
	uint64_t base;

	/* The low half of the offset of a thread-local symbol's word of the table, on the register that holds the high half added. */
	if (operand->u.mem.symbol != 0 && operand->u.mem.ref == CG_REF_TLS_IE) {
		base = sim_reg_get(m, operand->u.mem.base);
		return base + (uint64_t)sim_sext((uint64_t)sim_symbol_value(operand->u.mem.symbol, 0, CG_REF_TLS_IE) & 0xffffU, 16);
	}

	if (operand->u.mem.symbol != 0) {
		strcpy(m->error, "memory operand through a symbol");
		return 0;
	}

	/* A frame slot has a place; any other base is a register. */
	if (operand->u.mem.slot >= 0)
		base = sim_slot_address(m, operand->u.mem.slot);
	else
		base = sim_reg_get(m, operand->u.mem.base);

	/* Succeeded: the address. */
	return base + (uint64_t)operand->u.mem.disp;
}

/* The value of a symbol operand that a relocation of the high half and of the low half make of it. */
static int64_t
sim_toc_offset(
	const struct cg_operand *operand)
{
	return sim_symbol_value(operand->u.sym.symbol, operand->u.sym.addend, operand->u.sym.ref);
}

/* The mask of the bits start to end, numbered from the most significant bit of 64 (wrapping when start is above end). */
static uint64_t
sim_mask_bits(
	unsigned start,
	unsigned end)
{
	uint64_t mask;
	unsigned number;

	mask = 0;
	for (number = 0;
	     number < 64;
	     number++) {
		if (start <= end) {
			if (number >= start && number <= end)
				mask |= (uint64_t)1 << (63 - number);
		} else {
			if (number >= start || number <= end)
				mask |= (uint64_t)1 << (63 - number);
		}
	}

	/* Succeeded: the mask. */
	return mask;
}

/* Rotates a 64-bit value left. */
static uint64_t
sim_rotate(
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
sim_compare(
	struct sim *m,
	uint64_t left,
	uint64_t right,
	unsigned size,
	int is_signed)
{
	int64_t signed_left;
	int64_t signed_right;

	if (size == 4) {
		left &= 0xffffffffU;
		right &= 0xffffffffU;
		signed_left = sim_sext(left, 32);
		signed_right = sim_sext(right, 32);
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
sim_condition(
	const struct sim *m,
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
sim_check_fields(
	struct sim *m,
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
		if (inst->op[1].kind != CG_OPD_MEM && inst->op[2].kind == CG_OPD_IMM)
			is_signed16 = 1;
		break;

	case PPC_ADDIS:
		if (inst->op[2].kind == CG_OPD_IMM)
			is_signed16 = 1;
		break;

	case PPC_ORI:
	case PPC_ORIS:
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
			sprintf(m->error, "immediate %ld out of 16 signed bits", (long)value);
			return -1;
		}

		if (is_unsigned16 && (value < 0 || value > 65535)) {
			sprintf(m->error, "immediate %ld out of 16 unsigned bits", (long)value);
			return -1;
		}
	}

	if (inst->opcode == PPC_RLDICL || inst->opcode == PPC_RLDICR) {
		if (inst->op[2].u.imm < 0 || inst->op[2].u.imm > 63 || inst->op[3].u.imm < 0 || inst->op[3].u.imm > 63) {
			strcpy(m->error, "rotate field out of range");
			return -1;
		}
	}

	/* The displacement of a load or a store: 16 signed bits, a multiple of 4 for a doubleword. */
	if (inst->opcode == PPC_LOAD || inst->opcode == PPC_STORE || inst->opcode == PPC_LFS || inst->opcode == PPC_LFD || inst->opcode == PPC_STFS || inst->opcode == PPC_STFD) {
		count = (inst->opcode == PPC_LOAD || inst->opcode == PPC_LFS || inst->opcode == PPC_LFD) ? 1 : 0;
		value = inst->op[count].u.mem.disp;
		if (value < -32768 || value > 32767) {
			sprintf(m->error, "displacement %ld out of 16 signed bits", (long)value);
			return -1;
		}

		if ((inst->opcode == PPC_LOAD || inst->opcode == PPC_STORE) && inst->op[count].size == 8 && (value & 3) != 0) {
			sprintf(m->error, "doubleword displacement %ld is not a multiple of 4", (long)value);
			return -1;
		}
	}

	/* Succeeded: every field fits. */
	return 0;
}

/* What a callee does to the machine: it destroys the registers the convention leaves to it, the link word of the frame and the home of r3 to r10. */
static void
sim_clobber(
	struct sim *m)
{
	uint64_t r1;
	unsigned number;

	r1 = sim_reg_get(m, PPC_R1);
	for (number = 3;
	     number <= 12;
	     number++)
		sim_reg_put(m, number, Q(0xdead0000U, number));

	sim_reg_put(m, PPC_R0, Q(0xdead0000U, 0));
	for (number = 0;
	     number <= 13;
	     number++)
		m->fregs[PPC_F0 + number] = Q(0xdeadf000U, number);

	sim_reg_put(m, PPC_CTR, Q(0xdead0000U, 0x1000U));
	m->lt = 0;
	m->gt = 0;
	m->eq = 0;
	sim_write(m, r1 + 8, 8, Q(0x5a5a5a5aU, 0x5a5a5a08U));
	sim_write(m, r1 + 16, 8, Q(0x5a5a5a5aU, 0x5a5a5a10U));
	for (number = 0;
	     number < 8;
	     number++)
		sim_write(m, r1 + 32 + 8 * (uint64_t)number, 8, Q(0x5a5a5a5aU, 0x5a5a5a20U + number));
}

/* Does the part of a call the callee decides: the results, and what happens to r2 and to the next instruction. */
static void
sim_finish_call(
	struct sim *m,
	int indirect)
{
	uint64_t r1;
	unsigned number;

	r1 = sim_reg_get(m, PPC_R1);
	sim_reg_put(m, PPC_R3, m->result_gpr[0]);
	sim_reg_put(m, PPC_R4, m->result_gpr[1]);
	for (number = 0;
	     number < 8;
	     number++)
		m->fregs[PPC_F1 + number] = m->result_fpr[number];

	/* A call through a pointer ends in another module, whose TOC pointer is left in r2. */
	if (indirect) {
		sim_reg_put(m, PPC_R2, SIM_FOREIGN_TOC);
		m->expect = 2;
		return;
	}

	/* A direct call is followed by its nop; through a PLT stub the stub saved r2 and the callee left another one. */
	m->expect = 1;
	if (m->plt) {
		sim_write(m, r1 + 24, 8, sim_reg_get(m, PPC_R2));
		sim_reg_put(m, PPC_R2, SIM_FOREIGN_TOC);
		m->stub_active = 1;
	}
}

/* Records a call of a function outside the function under test. */
static void
sim_record_call(
	struct sim *m,
	uint64_t target,
	int indirect)
{
	struct sim_call *record;
	uint64_t r1;
	unsigned number;

	if (m->call_count >= SIM_CALL_LIMIT) {
		strcpy(m->error, "too many calls");
		return;
	}

	record = &m->calls[m->call_count];
	m->call_count++;
	r1 = sim_reg_get(m, PPC_R1);
	record->target = target;
	record->indirect = indirect;
	record->r1 = r1;
	record->r2 = sim_reg_get(m, PPC_R2);
	record->r12 = sim_reg_get(m, PPC_R12);
	record->ctr = sim_reg_get(m, PPC_CTR);
	record->toc_word = sim_read(m, r1 + 24, 8);
	for (number = 0;
	     number < 8;
	     number++)
		record->gpr[number] = sim_reg_get(m, PPC_R3 + number);

	for (number = 0;
	     number < 13;
	     number++)
		record->fpr[number] = m->fregs[PPC_F1 + number];

	for (number = 0;
	     number < 32;
	     number++)
		record->psa[number] = sim_read(m, r1 + 32 + 8 * (uint64_t)number, 8);
}

/* Returns doubleword number of the parameters a call was made with: a register for the first eight, else the save area. */
static uint64_t
sim_call_doubleword(
	const struct sim_call *call,
	unsigned number)
{
	if (number < 8)
		return call->gpr[number];

	/* Succeeded: the doubleword of the save area. */
	return call->psa[number];
}

/*
 * Executes a read-modify-write loop whole, as the one thread sees it: the object at the address in r3 is
 * read (zero extended), the operation of the loop's operand is made with r4, the result is written back at the size
 * of the access, and r5 holds the old value.  The registers the loop destroys (r6, r7, r8 and cr0) are given values
 * that no correct lowering reads afterwards.
 */
static int
sim_update_loop(
	struct sim *m,
	const struct cg_inst *inst)
{
	uint64_t address;
	uint64_t old_value;
	uint64_t operand;
	uint64_t new_value;
	uint64_t mask;
	unsigned operation;
	unsigned size;

	operation = (unsigned)(inst->op[0].u.imm & 255);
	size = (unsigned)(inst->op[0].u.imm >> 8);
	if (size != 1 && size != 2 && size != 4 && size != 8) {
		sprintf(m->error, "update loop of %u bytes", size);
		return -1;
	}

	mask = Q(0xffffffffU, 0xffffffffU);
	if (size != 8)
		mask = ((uint64_t)1 << (8 * size)) - 1;

	address = sim_reg_get(m, PPC_R3);
	operand = sim_reg_get(m, PPC_R4);
	old_value = sim_read(m, address, size);

	/* The six operations; the subtract is the old value less the operand. */
	switch (operation) {
	case IR_RMW_XCHG:
		new_value = operand;
		break;
	case IR_RMW_ADD:
		new_value = old_value + operand;
		break;
	case IR_RMW_SUB:
		new_value = old_value - operand;
		break;
	case IR_RMW_AND:
		new_value = old_value & operand;
		break;
	case IR_RMW_OR:
		new_value = old_value | operand;
		break;
	default:
		new_value = old_value ^ operand;
		break;
	}

	sim_write(m, address, size, new_value & mask);
	sim_reg_put(m, PPC_R5, old_value);
	sim_reg_put(m, PPC_R6, Q(0xdead0000U, 6));
	sim_reg_put(m, PPC_R7, Q(0xdead0000U, 7));
	sim_reg_put(m, PPC_R8, Q(0xdead0000U, 8));
	m->lt = 1;
	m->gt = 0;
	m->eq = 0;

	/* Succeeded unless an access went wrong. */
	if (m->error[0] != '\0')
		return -1;

	return 0;
}

/*
 * Executes a compare-and-exchange loop whole: the object at the address in r3 is read into r6, and r5 is
 * written to it when it equals r4 (an object narrower than a doubleword is compared at its width).  A test that sets interfere has another thread
 * change the object first.
 */
static int
sim_exchange_loop(
	struct sim *m,
	const struct cg_inst *inst)
{
	uint64_t address;
	uint64_t found;
	uint64_t mask;
	unsigned size;

	size = (unsigned)inst->op[0].u.imm;
	if (size != 1 && size != 2 && size != 4 && size != 8) {
		sprintf(m->error, "exchange loop of %u bytes", size);
		return -1;
	}

	mask = Q(0xffffffffU, 0xffffffffU);
	if (size != 8)
		mask = ((uint64_t)1 << (8 * size)) - 1;

	address = sim_reg_get(m, PPC_R3);
	if (m->interfere) {
		sim_write(m, address, size, (sim_read(m, address, size) + 100U) & mask);
		m->interfere = 0;
	}

	found = sim_read(m, address, size);
	if (found == (sim_reg_get(m, PPC_R4) & mask))
		sim_write(m, address, size, sim_reg_get(m, PPC_R5) & mask);

	sim_reg_put(m, PPC_R6, found);
	sim_reg_put(m, PPC_R7, Q(0xdead0000U, 7));
	sim_reg_put(m, PPC_R8, Q(0xdead0000U, 8));
	m->lt = 1;
	m->gt = 1;
	m->eq = 0;

	/* Succeeded unless an access went wrong. */
	if (m->error[0] != '\0')
		return -1;

	return 0;
}

/* Executes one MIR instruction other than a branch: returns 0, or -1 with the error set. */
static int
sim_execute(
	struct sim *m,
	const struct cg_inst *inst)
{
	uint64_t a;
	uint64_t b;
	uint64_t result;
	const char *name;
	unsigned long length;
	unsigned long position;
	double value;
	int64_t offset;

	/* The fields of the instruction must fit the encoding. */
	if (sim_check_fields(m, inst) != 0)
		return -1;

	switch (inst->opcode) {
	case PPC_LI:
		sim_reg_put(m, inst->op[0].u.reg, (uint64_t)inst->op[1].u.imm);
		break;

	case PPC_LIS:
		sim_reg_put(m, inst->op[0].u.reg, (uint64_t)(inst->op[1].u.imm * 65536));
		break;

	case PPC_ADDI:
		if (inst->op[1].kind == CG_OPD_MEM) {
			sim_reg_put(m, inst->op[0].u.reg, sim_effective_address(m, &inst->op[1]));
		} else if (inst->op[2].kind == CG_OPD_SYM) {
			/* The low half of the offset from the TOC pointer, as a signed 16-bit field. */
			offset = sim_toc_offset(&inst->op[2]);
			sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1) + (uint64_t)sim_sext((uint64_t)offset & 0xffffU, 16));
		} else {
			sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1) + (uint64_t)inst->op[2].u.imm);
		}
		break;

	case PPC_ADDIS:
		if (inst->op[2].kind == CG_OPD_SYM) {
			/* The high half adjusted for the sign of the low half. */
			offset = sim_toc_offset(&inst->op[2]);
			a = (uint64_t)(offset + 0x8000) >> 16;
			sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1) + (uint64_t)(sim_sext(a & 0xffffU, 16) * 65536));
		} else {
			sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1) + (uint64_t)(inst->op[2].u.imm * 65536));
		}
		break;

	case PPC_ADD:
		if (inst->op[2].kind == CG_OPD_SYM)
			sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1) + sim_reg_get(m, PPC_R13));
		else
			sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1) + sim_opd_get(m, inst, 2));
		break;

	case PPC_SUBF:
		sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 2) - sim_opd_get(m, inst, 1));
		break;

	case PPC_AND:
		sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1) & sim_opd_get(m, inst, 2));
		break;

	case PPC_OR:
		sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1) | sim_opd_get(m, inst, 2));
		break;

	case PPC_XOR:
		sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1) ^ sim_opd_get(m, inst, 2));
		break;

	case PPC_ORI:
		sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1) | (uint64_t)inst->op[2].u.imm);
		break;

	case PPC_RLWINM:
		a = sim_opd_get(m, inst, 1) & 0xffffffffU;
		result = sim_rotate((a << 32) | a, (unsigned)inst->op[2].u.imm) & sim_mask_bits((unsigned)(inst->op[3].u.imm >> 8) + 32, (unsigned)(inst->op[3].u.imm & 255) + 32);
		sim_reg_put(m, inst->op[0].u.reg, result);
		break;

	case PPC_RLDICL:
		result = sim_rotate(sim_opd_get(m, inst, 1), (unsigned)inst->op[2].u.imm) & sim_mask_bits((unsigned)inst->op[3].u.imm, 63);
		sim_reg_put(m, inst->op[0].u.reg, result);
		break;

	case PPC_RLDICR:
		result = sim_rotate(sim_opd_get(m, inst, 1), (unsigned)inst->op[2].u.imm) & sim_mask_bits(0, (unsigned)inst->op[3].u.imm);
		sim_reg_put(m, inst->op[0].u.reg, result);
		break;

	case PPC_EXTSB:
		sim_reg_put(m, inst->op[0].u.reg, (uint64_t)sim_sext(sim_opd_get(m, inst, 1), 8));
		break;

	case PPC_EXTSH:
		sim_reg_put(m, inst->op[0].u.reg, (uint64_t)sim_sext(sim_opd_get(m, inst, 1), 16));
		break;

	case PPC_EXTSW:
		sim_reg_put(m, inst->op[0].u.reg, (uint64_t)sim_sext(sim_opd_get(m, inst, 1), 32));
		break;

	case PPC_MR:
		sim_reg_put(m, inst->op[0].u.reg, sim_opd_get(m, inst, 1));
		break;

	case PPC_CMP:
		sim_compare(m, sim_opd_get(m, inst, 0), sim_opd_get(m, inst, 1), inst->op[0].size, 1);
		break;

	case PPC_CMPL:
		sim_compare(m, sim_opd_get(m, inst, 0), sim_opd_get(m, inst, 1), inst->op[0].size, 0);
		break;

	case PPC_CMPI:
		sim_compare(m, sim_opd_get(m, inst, 0), (uint64_t)inst->op[1].u.imm, inst->op[0].size, 1);
		break;

	case PPC_CMPLI:
		sim_compare(m, sim_opd_get(m, inst, 0), (uint64_t)inst->op[1].u.imm, inst->op[0].size, 0);
		break;

	case PPC_LOAD:
		sim_reg_put(m, inst->op[0].u.reg, sim_read(m, sim_effective_address(m, &inst->op[1]), inst->op[1].size));
		break;

	case PPC_STORE:
		sim_write(m, sim_effective_address(m, &inst->op[0]), inst->op[0].size, sim_opd_get(m, inst, 1));
		break;

	case PPC_LFD:
		m->fregs[inst->op[0].u.reg] = sim_read(m, sim_effective_address(m, &inst->op[1]), 8);
		break;

	case PPC_STFD:
		sim_write(m, sim_effective_address(m, &inst->op[0]), 8, m->fregs[inst->op[1].u.reg]);
		break;

	case PPC_LFS:
		/* A single is widened to a double when it is loaded. */
		value = (double)sim_bits_float((uint32_t)sim_read(m, sim_effective_address(m, &inst->op[1]), 4));
		m->fregs[inst->op[0].u.reg] = sim_double_bits(value);
		break;

	case PPC_STFS:
		/* A double is rounded to a single when it is stored. */
		sim_write(m, sim_effective_address(m, &inst->op[0]), 4, sim_float_bits((float)sim_bits_double(m->fregs[inst->op[1].u.reg])));
		break;

	case PPC_FRSP:
		value = (double)(float)sim_bits_double(m->fregs[inst->op[1].u.reg]);
		m->fregs[inst->op[0].u.reg] = sim_double_bits(value);
		break;

	case PPC_FMR:
		m->fregs[inst->op[0].u.reg] = m->fregs[inst->op[1].u.reg];
		break;

	case PPC_MTCTR:
		sim_reg_put(m, PPC_CTR, sim_opd_get(m, inst, 0));
		break;

	case PPC_TOC_RESTORE:
		sim_reg_put(m, PPC_R2, sim_read(m, sim_reg_get(m, PPC_R1) + 24, 8));
		break;

	case PPC_NOP_AFTER_CALL:
		/* Through a PLT stub the linker has made the nop a load of r2 from the TOC word. */
		if (m->stub_active) {
			sim_reg_put(m, PPC_R2, sim_read(m, sim_reg_get(m, PPC_R1) + 24, 8));
			m->stub_active = 0;
		}
		break;

	case PPC_BCTRL:
		sim_record_call(m, sim_reg_get(m, PPC_CTR), 1);
		sim_clobber(m);
		sim_finish_call(m, 1);
		break;

	case PPC_BL:
		/* The call that finds a thread-local block: r3 holds the address of the pair of words the symbol has in the table, and the call returns the address of the variable. */
		if (inst->op[0].u.sym.ref == CG_REF_TLS_GD) {
			a = sim_reg_get(m, PPC_R3);
			if (sim_reg_get(m, PPC_R2) != m->toc)
				strcpy(m->error, "r2 is not the TOC pointer at the thread-local call");

			if (sim_read(m, a, 8) != 1)
				strcpy(m->error, "the module number of the pair is not 1");

			b = sim_read(m, a + 8, 8);
			sim_clobber(m);
			sim_finish_call(m, 0);
			sim_reg_put(m, PPC_R3, SIM_TLS_BLOCK + b);
			break;
		}

		/* The library functions the lowering may call, and any other function is recorded. */
		name = ir_symbol_at(m->module, inst->op[0].u.sym.symbol - 1)->name;
		if (strcmp(name, "memcpy") == 0 || strcmp(name, "memset") == 0) {
			a = sim_reg_get(m, PPC_R3);
			b = sim_reg_get(m, PPC_R4);
			length = (unsigned long)sim_reg_get(m, PPC_R5);
			for (position = 0;
			     position < length;
			     position++) {
				if (name[3] == 'c')
					sim_write(m, a + position, 1, sim_read(m, b + position, 1));
				else
					sim_write(m, a + position, 1, b & 0xffU);
			}

			sim_clobber(m);
			sim_finish_call(m, 0);
			sim_reg_put(m, PPC_R3, a);
		} else {
			sim_record_call(m, (uint64_t)(inst->op[0].u.sym.symbol - 1), 0);
			sim_clobber(m);
			sim_finish_call(m, 0);
		}
		break;

	case PPC_SETCC:
		/* The value is the bit of cr0 the condition tests (the field is cr0 here: the only one a compare of integers writes). */
		if (inst->op[1].u.imm != 0) {
			strcpy(m->error, "set on a condition register field other than cr0");
			return -1;
		}

		sim_reg_put(m, inst->op[0].u.reg, sim_condition(m, inst->op[2].u.imm) ? 1U : 0U);
		break;

	case PPC_SYNC:
	case PPC_LWSYNC:
	case PPC_ISYNC:
		/* One thread: a barrier orders nothing that can be seen. */
		break;

	case PPC_ATOMIC_RMW_LOOP:
		return sim_update_loop(m, inst);

	case PPC_CMPXCHG_LOOP:
		return sim_exchange_loop(m, inst);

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
 * Runs a lowered function until it returns: 0, or -1 with the error text
 * set.
 */
static int
sim_run_function(
	struct sim *m)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned long steps;

	block_number = 0;
	inst_number = 0;
	steps = 0;

	/* Executes instructions one at a time, following branches. */
	for (;;) {
		steps++;
		if (steps > SIM_RUN_LIMIT) {
			strcpy(m->error, "step limit");
			return -1;
		}

		block = cg_block_at(m->func, block_number);
		if (inst_number >= cg_inst_count(block)) {
			strcpy(m->error, "fell off the end of a block");
			return -1;
		}

		inst = cg_inst_at(block, inst_number);

		/* A call is followed at once by its nop, and a call through a pointer by the restore of r2. */
		if (m->expect == 1 && inst->opcode != PPC_NOP_AFTER_CALL) {
			strcpy(m->error, "a direct call is not followed by its nop");
			return -1;
		}

		if (m->expect == 2 && inst->opcode != PPC_TOC_RESTORE) {
			strcpy(m->error, "a call through a pointer is not followed by the restore of r2");
			return -1;
		}

		if (m->expect != 0 && (inst->opcode == PPC_NOP_AFTER_CALL || inst->opcode == PPC_TOC_RESTORE)) {
			if (sim_execute(m, inst) != 0)
				return -1;

			m->expect = 0;
			inst_number++;
			continue;
		}

		switch (inst->opcode) {
		case PPC_B:
			block_number = inst->op[0].u.block;
			inst_number = 0;
			break;

		case PPC_BC:
			if (sim_condition(m, inst->op[1].u.imm)) {
				block_number = inst->op[2].u.block;
				inst_number = 0;
			} else {
				inst_number++;
			}
			break;

		case PPC_BLR:
			return 0;

		default:
			if (sim_execute(m, inst) != 0)
				return -1;

			inst_number++;
			break;
		}
	}
}

/* Starts a run: clears the machine, sets r1, r2 and the canaries, and chains the frame to the frame of the caller. */
static void
sim_start(
	struct sim *m,
	const struct fixture *fx,
	int plt)
{
	unsigned number;

	free(m->regs);
	free(m->fregs);
	memset(m, 0, sizeof(*m));
	memset(m->memory, 0xa5, sizeof(m->memory));
	m->reg_count = (size_t)CG_VREG_BASE + fx->out.vreg_count + 8;
	m->regs = calloc(m->reg_count, sizeof(uint64_t));
	m->fregs = calloc(m->reg_count, sizeof(uint64_t));
	m->module = &fx->module;
	m->func = &fx->out;
	m->plt = plt;
	m->regs[PPC_R1] = SIM_FRAME;
	m->toc = SIM_TOC;
	m->regs[PPC_R2] = SIM_TOC;
	for (number = PPC_R14;
	     number <= PPC_R31;
	     number++)
		m->regs[number] = SIM_CANARY + number;

	m->regs[PPC_R13] = SIM_THREAD_POINTER;

	for (number = PPC_F14;
	     number <= PPC_F31;
	     number++)
		m->fregs[number] = SIM_CANARY + number;

	sim_write(m, SIM_FRAME, 8, SIM_CALLER);
	sim_write(m, SIM_FRAME + 24, 8, SIM_CANARY);
}

/* Sets the doubleword of the parameter area (the register for the first eight, else the save area of the caller). */
static void
sim_set_doubleword(
	struct sim *m,
	unsigned number,
	uint64_t value)
{
	if (number < 8)
		m->regs[PPC_R3 + number] = value;
	else
		sim_write(m, SIM_CALLER + 32 + 8 * (uint64_t)number, 8, value);
}

/* Sets floating register f(number), number from 1. */
static void
sim_set_float(
	struct sim *m,
	unsigned number,
	uint64_t bits)
{
	m->fregs[PPC_F0 + number] = bits;
}

/* Runs the function and checks what has to hold after any function: the stack pointer, r2, the callee-saved registers and the back chain. */
static int
sim_run(
	struct sim *m,
	const char *name)
{
	char what[32];
	unsigned number;
	int status;

	status = sim_run_function(m);
	if (status != 0)
		printf("  in case %s: machine error: %s\n", name, m->error);

	CHECK_I64(status, 0);
	if (status != 0)
		return status;

	sim_check(name, "r1 after the function", m->regs[PPC_R1], SIM_FRAME);
	sim_check(name, "r2 after the function", m->regs[PPC_R2], m->toc);
	sim_check(name, "the back chain", sim_read(m, SIM_FRAME, 8), SIM_CALLER);
	CHECK_I64(m->expect, 0);
	CHECK_I64(m->stub_active, 0);

	/* At every call the stack pointer and r2 are the function's own; a call through a pointer has the address in r12 and in the count register and has saved r2 in the TOC word. */
	for (number = 0;
	     number < m->call_count;
	     number++) {
		sim_check(name, "r1 at a call", m->calls[number].r1, SIM_FRAME);
		sim_check(name, "r2 at a call", m->calls[number].r2, m->toc);
		if (m->calls[number].indirect) {
			sim_check(name, "r12 at a call through a pointer", m->calls[number].r12, m->calls[number].target);
			sim_check(name, "ctr at a call through a pointer", m->calls[number].ctr, m->calls[number].target);
			sim_check(name, "the TOC word at a call through a pointer", m->calls[number].toc_word, m->toc);
		}
	}

	/* The thread pointer is the machine's, and no function changes it. */
	sim_check(name, "the thread pointer r13", m->regs[PPC_R13], SIM_THREAD_POINTER);
	for (number = PPC_R14;
	     number <= PPC_R31;
	     number++) {
		sprintf(what, "callee-saved r%u", number);
		sim_check(name, what, m->regs[number], SIM_CANARY + number);
	}

	for (number = PPC_F14;
	     number <= PPC_F31;
	     number++) {
		sprintf(what, "callee-saved f%u", number - PPC_F0);
		sim_check(name, what, m->fregs[number], SIM_CANARY + number);
	}

	/* Succeeded. */
	return 0;
}

/* Lowers the function f of the IR text and gives the arguments of its first call the extension of a C type (0 none, 1 sign, 2 zero); returns 1 when it is ready to run. */
static int
sim_prepare_ext(
	struct fixture *fx,
	const char *text,
	const unsigned char *extensions,
	unsigned extension_count)
{
	const struct ir_func *func;
	struct ir_block *block;
	struct ir_inst *inst;
	uint32_t number;
	unsigned index;
	int status;

	status = fixture_parse_text(fx, text, strlen(text));
	if (status == 0) {
		func = fixture_function(fx, "f");
		block = func == NULL ? NULL : ir_block_at(func, 0);
		for (number = 0;
		     extension_count != 0 && block != NULL && number < ir_inst_count(block);
		     number++) {
			inst = ir_inst_at(block, number);
			if (inst->call == NULL)
				continue;

			for (index = 0;
			     index < extension_count && index < inst->call->arg_count;
			     index++) {
				if (extensions[index] == 1)
					inst->call->args[index].ext = IR_EXT_SIGN;
				else if (extensions[index] == 2)
					inst->call->args[index].ext = IR_EXT_ZERO;
			}

			break;
		}

		status = fixture_lower(fx, "f");
	}

	return status == 0;
}

/* Lowers the function f of the IR text; returns 1 when it is ready to run. */
static int
sim_prepare(
	struct fixture *fx,
	const char *text)
{
	return sim_prepare_ext(fx, text, NULL, 0);
}

/* Lowers the function f of IR text given as lines ended by NULL; returns 1 when it is ready to run. */
static int
sim_prepare_lines(
	struct fixture *fx,
	const char *const *lines)
{
	int status;

	status = fixture_parse(fx, lines);
	if (status == 0)
		status = fixture_lower(fx, "f");

	return status == 0;
}

/* The state of the generator of the test values. */
static uint64_t sim_state = Q(0x2545f491U, 0x4f6cdd1dU);

/* Returns the next test value. */
static uint64_t
sim_random(void)
{
	return next_random(&sim_state);
}

/* The ways the tests that run a direct call try it: straight, and through a PLT stub. */
#define SIM_MODES	2

/* Checks the direct and the integer argument registers of a call: nine to ten arguments, the first eight in r3 to r10 and the rest in the save area. */
static void
test_sem_direct_integers(void)
{
	static const char text[] =
		"declare func $g\n"
		"func $f global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, i64 v9, i64 v10) -> i64 {\n"
		"b0:\n"
		"  v11 = call.i64 $g(i64 v10, i64 v9, i64 v8, i64 v7, i64 v6, i64 v5, i64 v4, i64 v3, i64 v2, i64 v1)\n"
		"  ret v11\n"
		"}\n";
	struct fixture fx;
	struct sim *m;
	uint64_t p[10];
	unsigned number;
	int plt;
	char name[48];
	char what[32];

	m = &the_sim;
	if (!sim_prepare(&fx, text)) {
		fixture_free(&fx);
		return;
	}

	for (plt = 0;
	     plt < SIM_MODES;
	     plt++) {
		sprintf(name, "direct integers plt=%d", plt);
		sim_start(m, &fx, plt);

		/* v1 to v8 arrive in r3 to r10, v9 and v10 in the save area of the caller after them. */
		for (number = 0;
		     number < 10;
		     number++) {
			p[number] = Q(0x1000U + number, 0x100U * number + 7);
			sim_set_doubleword(m, number, p[number]);
		}

		m->result_gpr[0] = Q(0xabcdef01U, 0x23456789U);
		if (sim_run(m, name) == 0) {
			sim_counts[SIM_COUNT_DIRECT]++;
			CHECK_U64(m->call_count, 1);

			/* The arguments are v10 down to v1: eight in r3 to r10 and v2, v1 at 64 and 72 above the save area made for the call. */
			for (number = 0;
			     number < 8;
			     number++) {
				sprintf(what, "r%u", 3 + number);
				sim_check(name, what, m->calls[0].gpr[number], p[9 - number]);
			}

			sim_check(name, "doubleword 8", m->calls[0].psa[8], p[1]);
			sim_check(name, "doubleword 9", m->calls[0].psa[9], p[0]);
			sim_check(name, "the result", m->regs[PPC_R3], Q(0xabcdef01U, 0x23456789U));
		}
	}

	fixture_free(&fx);
}

/* Checks that a narrow argument is widened by the signedness of its C type, and a narrow result by its own. */
static void
test_sem_narrow_arguments(void)
{
	static const char text[] =
		"declare func $g\n"
		"func $f global (i8 v1, i16 v2, i32 v3, i8 v4, i16 v5, i32 v6) -> i32 {\n"
		"b0:\n"
		"  v7 = call.i32 $g(i8 v1, i16 v2, i32 v3, i8 v4, i16 v5, i32 v6)\n"
		"  ret v7\n"
		"}\n";
	static const unsigned char extensions[6] = { 1, 1, 1, 2, 2, 2 };
	struct fixture fx;
	struct sim *m;
	uint64_t r[6];
	uint64_t returned;
	unsigned number;
	unsigned trial;
	int plt;
	char name[48];

	m = &the_sim;
	if (!sim_prepare_ext(&fx, text, extensions, 6)) {
		fixture_free(&fx);
		return;
	}

	for (plt = 0;
	     plt < SIM_MODES;
	     plt++) {
		for (trial = 0;
		     trial < 60;
		     trial++) {
			sprintf(name, "narrow arguments plt=%d trial %u", plt, trial);
			sim_start(m, &fx, plt);

			/* The registers carry random bits above the width of the type. */
			for (number = 0;
			     number < 6;
			     number++) {
				r[number] = sim_random();
				m->regs[PPC_R3 + number] = r[number];
			}

			returned = sim_random();
			m->result_gpr[0] = returned;
			if (sim_run(m, name) != 0) {
				fixture_free(&fx);
				return;
			}

			sim_counts[SIM_COUNT_DIRECT]++;
			sim_check(name, "r3", m->calls[0].gpr[0], (uint64_t)sim_sext(r[0], 8));
			sim_check(name, "r4", m->calls[0].gpr[1], (uint64_t)sim_sext(r[1], 16));
			sim_check(name, "r5", m->calls[0].gpr[2], (uint64_t)sim_sext(r[2], 32));
			sim_check(name, "r6", m->calls[0].gpr[3], r[3] & 0xffU);
			sim_check(name, "r7", m->calls[0].gpr[4], r[4] & 0xffffU);
			sim_check(name, "r8", m->calls[0].gpr[5], r[5] & 0xffffffffU);

			/* The 32-bit result is returned sign-extended whatever the callee left above it. */
			sim_check(name, "the 32-bit result", m->regs[PPC_R3], (uint64_t)sim_sext(returned, 32));
		}
	}

	fixture_free(&fx);
}

/* Checks floating arguments: thirteen in f1 to f13 (each skipping the general register of its doubleword), the next in the save area, floats widened in the register and in the low word of the doubleword, and the mix of integers and floats. */
static void
test_sem_float_arguments(void)
{
	static const char many[] =
		"declare func $g\n"
		"func $f global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, f64 v12, f64 v13, f64 v14, f32 v15, f32 v16) -> f64 {\n"
		"b0:\n"
		"  v17 = call.f64 $g(f64 v13, f64 v12, f64 v11, f64 v10, f64 v9, f64 v8, f64 v7, f64 v6, f64 v5, f64 v4, f64 v3, f64 v2, f64 v1, f64 v14, f32 v15, f32 v16)\n"
		"  ret v17\n"
		"}\n";
	static const char mixed[] =
		"declare func $g\n"
		"func $f global (i32 v1, f64 v2, f32 v3, i64 v4, f32 v5, f64 v6) -> void {\n"
		"b0:\n"
		"  call.void $g(i32 v1, f64 v2, f32 v3, i64 v4, f32 v5, f64 v6)\n"
		"  ret\n"
		"}\n";
	static const unsigned char extensions[6] = { 1, 0, 0, 0, 0, 0 };
	struct fixture fx;
	struct sim *m;
	uint64_t bits[16];
	uint64_t garbage;
	unsigned number;
	int plt;
	char name[48];
	char what[32];

	m = &the_sim;

	/* Fourteen doubles and two floats: v1 to v13 in f1 to f13, v14 in the doubleword 13, v15 and v16 in the doublewords 14 and 15 (the low words). */
	if (sim_prepare(&fx, many)) {
		for (plt = 0;
		     plt < SIM_MODES;
		     plt++) {
			sprintf(name, "many floats plt=%d", plt);
			sim_start(m, &fx, plt);
			for (number = 0;
			     number < 14;
			     number++)
				bits[number] = sim_double_bits(1.25 * (double)(number + 1) + 0.0009765625);

			bits[14] = sim_double_bits((double)2.5f);
			bits[15] = sim_double_bits((double)-7.75f);
			for (number = 0;
			     number < 13;
			     number++)
				sim_set_float(m, number + 1, bits[number]);

			sim_set_doubleword(m, 13, bits[13]);
			garbage = sim_random();
			sim_set_doubleword(m, 14, (garbage & Q(0xffffffffU, 0)) | sim_float_bits(2.5f));
			sim_set_doubleword(m, 15, (garbage & Q(0xffffffffU, 0)) | sim_float_bits(-7.75f));
			m->result_fpr[0] = sim_double_bits(123.5);
			if (sim_run(m, name) == 0) {
				sim_counts[SIM_COUNT_FLOAT]++;
				for (number = 0;
				     number < 13;
				     number++) {
					sprintf(what, "f%u", number + 1);
					sim_check(name, what, m->calls[0].fpr[number], bits[12 - number]);
				}

				sim_check(name, "doubleword 13", m->calls[0].psa[13], bits[13]);
				sim_check_masked(name, "doubleword 14", m->calls[0].psa[14], sim_float_bits(2.5f), 0xffffffffU);
				sim_check_masked(name, "doubleword 15", m->calls[0].psa[15], sim_float_bits(-7.75f), 0xffffffffU);
				sim_check(name, "the result", m->fregs[PPC_F1], sim_double_bits(123.5));
			}
		}
	}

	fixture_free(&fx);

	/* The doubleword numbers are 0 (r3), 1 (f1), 2 (f2), 3 (r6), 4 (f3), 5 (f4). */
	if (sim_prepare_ext(&fx, mixed, extensions, 6)) {
		for (plt = 0;
		     plt < SIM_MODES;
		     plt++) {
			for (number = 0;
			     number < 40;
			     number++) {
				sprintf(name, "mixed floats plt=%d trial %u", plt, number);
				sim_start(m, &fx, plt);
				bits[0] = sim_random();
				bits[1] = sim_double_bits(3.125 * (double)(number + 1));
				bits[2] = sim_double_bits((double)(0.5f * (float)(number + 1)));
				bits[3] = sim_random();
				bits[4] = sim_double_bits((double)(0.125f * (float)(number + 3)));
				bits[5] = sim_double_bits(-1.5 * (double)(number + 1));
				m->regs[PPC_R3] = bits[0];
				sim_set_float(m, 1, bits[1]);
				sim_set_float(m, 2, bits[2]);
				m->regs[PPC_R6] = bits[3];
				sim_set_float(m, 3, bits[4]);
				sim_set_float(m, 4, bits[5]);
				if (sim_run(m, name) != 0)
					break;

				sim_counts[SIM_COUNT_FLOAT]++;
				sim_check(name, "r3", m->calls[0].gpr[0], (uint64_t)sim_sext(bits[0], 32));
				sim_check(name, "f1", m->calls[0].fpr[0], bits[1]);
				sim_check(name, "f2", m->calls[0].fpr[1], bits[2]);
				sim_check(name, "r6", m->calls[0].gpr[3], bits[3]);
				sim_check(name, "f3", m->calls[0].fpr[2], bits[4]);
				sim_check(name, "f4", m->calls[0].fpr[3], bits[5]);
			}
		}
	}

	fixture_free(&fx);
}

/* Checks a call with no prototype (a floating argument goes to its floating register and to the general register of its doubleword) and a variable argument call (floating arguments go to the general registers only). */
static void
test_sem_prototype_modes(void)
{
	static const char unprototyped[] =
		"declare func $g\n"
		"func $f global (i32 v1, f64 v2, f64 v3) -> void {\n"
		"b0:\n"
		"  call.void $g(i32 v1, f64 v2, f64 v3) unprototyped\n"
		"  ret\n"
		"}\n";
	static const char variadic[] =
		"declare func $g\n"
		"func $f global (i64 v1, f64 v2, f32 v3, i32 v4) -> i32 {\n"
		"b0:\n"
		"  v5 = call.i32 $g(i64 v1, f64 v2, f32 v3, i32 v4) fixed 1 variadic\n"
		"  ret v5\n"
		"}\n";
	static const unsigned char extensions[4] = { 0, 0, 0, 1 };
	static const unsigned char unprototyped_extensions[3] = { 1, 0, 0 };
	struct fixture fx;
	struct sim *m;
	uint64_t b;
	uint64_t c;
	uint64_t a;
	uint64_t d;
	unsigned number;
	int plt;
	char name[48];

	m = &the_sim;
	if (sim_prepare_ext(&fx, unprototyped, unprototyped_extensions, 3)) {
		for (plt = 0;
		     plt < SIM_MODES;
		     plt++) {
			sprintf(name, "unprototyped plt=%d", plt);
			sim_start(m, &fx, plt);
			a = sim_random();
			b = sim_double_bits(-2.75);
			c = sim_double_bits(1024.0625);
			m->regs[PPC_R3] = a;
			sim_set_float(m, 1, b);
			sim_set_float(m, 2, c);
			if (sim_run(m, name) == 0) {
				sim_counts[SIM_COUNT_FLOAT]++;
				sim_check(name, "r3", m->calls[0].gpr[0], (uint64_t)sim_sext(a, 32));
				sim_check(name, "f1", m->calls[0].fpr[0], b);
				sim_check(name, "f2", m->calls[0].fpr[1], c);
				sim_check(name, "r4 holds f1", m->calls[0].gpr[1], b);
				sim_check(name, "r5 holds f2", m->calls[0].gpr[2], c);
			}
		}
	}

	fixture_free(&fx);

	/* Unnamed arguments: the double in r4, the float in the low word of r5, the int (sign-extended) in r6; no floating register is made to carry them. */
	if (sim_prepare_ext(&fx, variadic, extensions, 4)) {
		for (plt = 0;
		     plt < SIM_MODES;
		     plt++) {
			for (number = 0;
			     number < 20;
			     number++) {
				sprintf(name, "variadic call plt=%d trial %u", plt, number);
				sim_start(m, &fx, plt);
				a = sim_random();
				b = sim_double_bits(6.5 * (double)(number + 1));
				c = sim_double_bits((double)(0.75f * (float)(number + 1)));
				d = sim_random();
				m->regs[PPC_R3] = a;
				sim_set_float(m, 1, b);
				sim_set_float(m, 2, c);
				m->regs[PPC_R6] = d;
				m->result_gpr[0] = sim_random();
				if (sim_run(m, name) != 0)
					break;

				sim_counts[SIM_COUNT_VARIADIC]++;
				sim_check(name, "r3", m->calls[0].gpr[0], a);
				sim_check(name, "r4 holds the double", m->calls[0].gpr[1], b);
				sim_check_masked(name, "r5 holds the float", m->calls[0].gpr[2], sim_float_bits(0.75f * (float)(number + 1)), 0xffffffffU);
				sim_check(name, "r6", m->calls[0].gpr[3], (uint64_t)sim_sext(d, 32));
				sim_check(name, "the result", m->regs[PPC_R3], (uint64_t)sim_sext(m->result_gpr[0], 32));
			}
		}
	}

	fixture_free(&fx);
}

/* The image of doubleword number of an aggregate in a register, and the mask of its bits that are defined: a whole doubleword, the last bytes of an aggregate larger than a doubleword at the high end, and an aggregate smaller than a doubleword at the low end. */
static void
sim_aggregate_image(
	const unsigned char *bytes,
	unsigned size,
	unsigned number,
	uint64_t *image,
	uint64_t *mask)
{
	unsigned first;
	unsigned count;
	unsigned position;
	uint64_t value;

	first = 8 * number;
	count = size - first < 8 ? size - first : 8;
	value = 0;
	for (position = 0;
	     position < count;
	     position++)
		value = (value << 8) | bytes[first + position];

	if (count == 8) {
		*image = value;
		*mask = ~(uint64_t)0;
	} else if (size < 8) {
		*image = value;
		*mask = ((uint64_t)1 << (8 * count)) - 1;
	} else {
		*image = value << (8 * (8 - count));
		*mask = ~(uint64_t)0 << (8 * (8 - count));
	}
}

/* The value a member of a homogeneous floating aggregate has in a floating register: a double as it is, a float widened. */
static uint64_t
sim_member_register(
	const unsigned char *bytes,
	unsigned member_size)
{
	uint64_t value;
	unsigned position;

	value = 0;
	for (position = 0;
	     position < member_size;
	     position++)
		value = (value << 8) | bytes[position];

	if (member_size == 4)
		return sim_double_bits((double)sim_bits_float((uint32_t)value));

	/* Succeeded: the bits of the double. */
	return value;
}

/* Writes the text of the aggregate A(index) of the given size, alignment and member size (0 for one with no floating members). */
static void
sim_aggregate_text(
	struct zc_buf *text,
	unsigned index,
	unsigned size,
	unsigned align,
	unsigned member_size)
{
	unsigned offset;

	zc_buf_printf(text, "agg A%u size %u align %u", index, size, align);
	if (member_size != 0) {
		zc_buf_puts(text, " leaves");
		for (offset = 0;
		     offset < size;
		     offset += member_size)
			zc_buf_printf(text, " %u:%s", offset, member_size == 8 ? "f64" : "f32");
	}

	zc_buf_puts(text, "\n");
}

/* Fills the bytes of an aggregate: floating members of a size, or a pattern. */
static void
sim_aggregate_bytes(
	unsigned char *bytes,
	unsigned size,
	unsigned member_size,
	unsigned seed)
{
	unsigned number;
	unsigned position;
	uint64_t bits;

	if (member_size == 0) {
		for (number = 0;
		     number < size;
		     number++)
			bytes[number] = (unsigned char)((seed * 29 + 7 * number + 0x41) & 0xffU);

		return;
	}

	for (number = 0;
	     number * member_size < size;
	     number++) {
		if (member_size == 8)
			bits = sim_double_bits(1.5 * (double)(number + 1) + (double)seed * 0.015625);
		else
			bits = sim_float_bits(0.25f * (float)(number + 1) + (float)seed * 0.5f);

		for (position = 0;
		     position < member_size;
		     position++)
			bytes[number * member_size + position] = (unsigned char)(bits >> (8 * (member_size - 1 - position)));
	}
}

/* The number of an aggregate's alignment from its size. */
static unsigned
sim_aggregate_align(
	unsigned size,
	unsigned member_size)
{
	if (member_size != 0)
		return member_size;

	if ((size % 2) != 0)
		return 1;

	if ((size % 4) != 0)
		return 2;

	if ((size % 8) != 0)
		return 4;

	return 8;
}

/*
 * Passes an aggregate through a function: f receives integers, doubles and the
 * aggregate by value (the integers and doubles first, so that the aggregate
 * starts at an arbitrary place of the parameter list), keeps the aggregate in
 * a slot and calls g with the same parameters.  Both the entry and the call
 * are checked: the registers and the doublewords of the parameter area are
 * built from the aggregate's bytes by the rules of the ELF V2 ABI written
 * here (a homogeneous floating aggregate of up to eight members of one type
 * takes a floating register for each member while there are any, and the
 * doublewords of the members that found none are passed whole in general
 * registers or the save area; the others are doublewords of the memory image,
 * a short aggregate at the low end of its register, the last part of a long
 * one at the high end), the slot must hold the bytes, and the call's
 * registers and doublewords must be the same.
 */
static void
sim_aggregate_roundtrip(
	const char *name,
	const unsigned char *bytes,
	unsigned size,
	unsigned member_size,
	unsigned ints,
	unsigned floats,
	int plt)
{
	struct zc_buf text;
	struct fixture fx;
	struct sim *m;
	uint64_t ints_in[16];
	uint64_t floats_in[16];
	unsigned image_needed[24];
	int in_register[16];
	unsigned members;
	unsigned doublewords;
	unsigned first;
	unsigned first_float;
	unsigned number;
	unsigned member_double;
	uint64_t image;
	uint64_t mask;
	uint64_t actual;
	char what[48];
	int hfa;
	int status;

	/* The shape: a homogeneous floating aggregate has at most eight members. */
	hfa = member_size != 0 && size / member_size <= 8;
	members = member_size != 0 ? size / member_size : 0;
	doublewords = (size + 7) / 8;
	first = ints + floats;
	first_float = floats + 1;

	/* The text of the function: v1 to v(ints + floats) are the leading parameters, the aggregate is in s0. */
	zc_buf_init(&text);
	sim_aggregate_text(&text, 0, size, sim_aggregate_align(size, member_size), member_size);
	zc_buf_puts(&text, "declare func $g\nfunc $f global (");
	for (number = 0;
	     number < ints + floats;
	     number++)
		zc_buf_printf(&text, "%s%s v%u", number == 0 ? "" : ", ", number < ints ? "i64" : "f64", number + 1);

	zc_buf_printf(&text, "%sblk A0 s0) -> void {\n  slot s0 size %u align %u taken\nb0:\n  v%u = slotaddr s0\n  call.void $g(", first == 0 ? "" : ", ", size, sim_aggregate_align(size, member_size), first + 1);
	for (number = 0;
	     number < ints + floats;
	     number++)
		zc_buf_printf(&text, "%s%s v%u", number == 0 ? "" : ", ", number < ints ? "i64" : "f64", number + 1);

	zc_buf_printf(&text, "%sblk A0 v%u)\n  ret\n}\n", first == 0 ? "" : ", ", first + 1);
	zc_buf_putc(&text, 0);
	status = fixture_parse_text(&fx, (const char *)text.data, text.length - 1);
	zc_buf_free(&text);
	if (status == 0)
		status = fixture_lower(&fx, "f");

	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  in case %s: did not lower\n", name);
		fixture_free(&fx);
		return;
	}

	m = &the_sim;
	sim_start(m, &fx, plt);

	/* The leading parameters: integers in the doublewords from 0, doubles after them (each in the next floating register, its doubleword skipped). */
	for (number = 0;
	     number < ints;
	     number++) {
		ints_in[number] = sim_random();
		sim_set_doubleword(m, number, ints_in[number]);
	}

	for (number = 0;
	     number < floats;
	     number++) {
		floats_in[number] = sim_double_bits(2.5 + 0.75 * (double)number);
		sim_set_float(m, number + 1, floats_in[number]);
	}

	/* Which members of the aggregate are in a floating register, and which doublewords of it are passed whole. */
	for (number = 0;
	     number < 24;
	     number++)
		image_needed[number] = 0;

	for (number = 0;
	     number < 16;
	     number++)
		in_register[number] = 0;

	for (number = 0;
	     hfa && number < members;
	     number++) {
		in_register[number] = first_float + number <= 13;
		member_double = member_size == 8 ? number : number / 2;
		if (!in_register[number])
			image_needed[member_double] = 1;
	}

	if (!hfa) {
		for (number = 0;
		     number < doublewords;
		     number++)
			image_needed[number] = 1;
	}

	/* The inputs of the aggregate: its floating registers and its doublewords, with random bits where the image has none defined. */
	for (number = 0;
	     hfa && number < members;
	     number++) {
		if (in_register[number])
			sim_set_float(m, first_float + number, sim_member_register(bytes + number * member_size, member_size));
	}

	for (number = 0;
	     number < doublewords;
	     number++) {
		if (!image_needed[number])
			continue;

		sim_aggregate_image(bytes, size, number, &image, &mask);
		sim_set_doubleword(m, first + number, (image & mask) | (sim_random() & ~mask));
	}

	if (sim_run(m, name) == 0) {
		sim_counts[SIM_COUNT_AGGREGATE]++;
		CHECK_U64(m->call_count, 1);

		/* The slot of the parameter holds the bytes, and nothing after them. */
		for (number = 0;
		     number < size;
		     number++) {
			sprintf(what, "byte %u of the slot", number);
			sim_check(name, what, sim_read(m, SIM_SLOTS + number, 1), bytes[number]);
		}

		sim_check(name, "the byte after the slot's aggregate", sim_read(m, SIM_SLOTS + size, 1), 0xa5U);

		/* The call has the leading arguments and the aggregate as the layout places it. */
		for (number = 0;
		     number < ints;
		     number++) {
			sprintf(what, "integer %u", number);
			sim_check(name, what, sim_call_doubleword(&m->calls[0], number), ints_in[number]);
		}

		for (number = 0;
		     number < floats;
		     number++) {
			sprintf(what, "double %u", number);
			sim_check(name, what, m->calls[0].fpr[number], floats_in[number]);
		}

		for (number = 0;
		     hfa && number < members;
		     number++) {
			if (!in_register[number])
				continue;

			sprintf(what, "member %u in f%u", number, first_float + number);
			sim_check(name, what, m->calls[0].fpr[first_float - 1 + number], sim_member_register(bytes + number * member_size, member_size));
		}

		for (number = 0;
		     number < doublewords;
		     number++) {
			if (!image_needed[number])
				continue;

			sim_aggregate_image(bytes, size, number, &image, &mask);
			actual = sim_call_doubleword(&m->calls[0], first + number);
			sprintf(what, "doubleword %u", first + number);
			sim_check_masked(name, what, actual, image, mask);
		}
	}

	fixture_free(&fx);
}

/* Passes aggregates of many shapes through a function, with the leading parameters that put the aggregate at different places of the parameter list. */
static void
test_sem_aggregates(void)
{
	static const unsigned hfa_sizes[][2] = {
		{ 8, 1 }, { 8, 2 }, { 8, 3 }, { 8, 4 }, { 8, 5 }, { 8, 8 }, { 8, 9 },
		{ 4, 1 }, { 4, 2 }, { 4, 3 }, { 4, 4 }, { 4, 5 }, { 4, 7 }, { 4, 8 }, { 4, 9 }
	};
	static const unsigned hfa_leading[][2] = {
		{ 0, 0 }, { 1, 0 }, { 0, 1 }, { 3, 2 }, { 7, 0 }, { 0, 7 }, { 0, 12 }, { 2, 9 }, { 6, 7 }, { 0, 13 }, { 9, 0 }
	};
	static const unsigned int_sizes[] = {
		1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 20, 24, 31, 32, 33, 40, 48, 63, 64, 65, 72, 80, 96
	};
	static const unsigned int_leading[][2] = {
		{ 0, 0 }, { 1, 0 }, { 3, 0 }, { 6, 0 }, { 7, 0 }, { 8, 0 }, { 0, 3 }
	};
	unsigned char bytes[128];
	char name[80];
	unsigned number;
	unsigned lead;
	unsigned size;
	int plt;

	/* Homogeneous floating aggregates of doubles and floats, up to nine members (the ninth makes it an ordinary aggregate). */
	for (number = 0;
	     number < sizeof(hfa_sizes) / sizeof(hfa_sizes[0]);
	     number++) {
		for (lead = 0;
		     lead < sizeof(hfa_leading) / sizeof(hfa_leading[0]);
		     lead++) {
			size = hfa_sizes[number][0] * hfa_sizes[number][1];
			sim_aggregate_bytes(bytes, size, hfa_sizes[number][0], number + lead);
			for (plt = 0;
			     plt < SIM_MODES;
			     plt++) {
				sprintf(name, "%u x f%u after %u ints and %u doubles plt=%d", hfa_sizes[number][1], 8 * hfa_sizes[number][0], hfa_leading[lead][0], hfa_leading[lead][1], plt);
				sim_aggregate_roundtrip(name, bytes, size, hfa_sizes[number][0], hfa_leading[lead][0], hfa_leading[lead][1], plt);
			}
		}
	}

	/* Aggregates of integers of every size from 1 to 96 bytes. */
	for (number = 0;
	     number < sizeof(int_sizes) / sizeof(int_sizes[0]);
	     number++) {
		for (lead = 0;
		     lead < sizeof(int_leading) / sizeof(int_leading[0]);
		     lead++) {
			size = int_sizes[number];
			sim_aggregate_bytes(bytes, size, 0, number + lead);
			for (plt = 0;
			     plt < SIM_MODES;
			     plt++) {
				sprintf(name, "%u bytes after %u ints and %u doubles plt=%d", size, int_leading[lead][0], int_leading[lead][1], plt);
				sim_aggregate_roundtrip(name, bytes, size, 0, int_leading[lead][0], int_leading[lead][1], plt);
			}
		}
	}
}

/* The place a test puts the aggregates it returns and receives. */
#define SIM_RESULT_BUFFER	(SIM_DATA + 0x100U)
#define SIM_RESULT_SOURCE	(SIM_DATA + 0x800U)

/*
 * Checks the return of an aggregate by a function: a homogeneous floating
 * aggregate in f1 and on, another of up to 16 bytes in r3 and r4 (a short one
 * at the low end, the last part of a long one at the high end), a larger one
 * copied to the buffer whose address arrived in r3.
 */
static void
sim_aggregate_returned(
	const char *name,
	const unsigned char *bytes,
	unsigned size,
	unsigned member_size)
{
	struct zc_buf text;
	struct fixture fx;
	struct sim *m;
	uint64_t image;
	uint64_t mask;
	unsigned number;
	unsigned members;
	int hfa;
	int hidden;
	int status;
	char what[40];

	hfa = member_size != 0 && size / member_size <= 8;
	members = member_size != 0 ? size / member_size : 0;
	hidden = !hfa && size > 16;
	zc_buf_init(&text);
	sim_aggregate_text(&text, 0, size, sim_aggregate_align(size, member_size), member_size);
	zc_buf_puts(&text, "func $f global (i64 v1) -> blk A0 {\nb0:\n  ret v1\n}\n");
	zc_buf_putc(&text, 0);
	status = fixture_parse_text(&fx, (const char *)text.data, text.length - 1);
	zc_buf_free(&text);
	if (status == 0)
		status = fixture_lower(&fx, "f");

	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  in case %s: did not lower\n", name);
		fixture_free(&fx);
		return;
	}

	m = &the_sim;
	sim_start(m, &fx, 0);
	for (number = 0;
	     number < size;
	     number++)
		sim_write(m, SIM_RESULT_SOURCE + number, 1, bytes[number]);

	if (hidden) {
		m->regs[PPC_R3] = SIM_RESULT_BUFFER;
		m->regs[PPC_R4] = SIM_RESULT_SOURCE;
	} else {
		m->regs[PPC_R3] = SIM_RESULT_SOURCE;
	}

	if (sim_run(m, name) == 0) {
		sim_counts[SIM_COUNT_RETURN]++;
		if (hfa) {
			for (number = 0;
			     number < members;
			     number++) {
				sprintf(what, "f%u", number + 1);
				sim_check(name, what, m->fregs[PPC_F1 + number], sim_member_register(bytes + number * member_size, member_size));
			}
		} else if (hidden) {
			sim_check(name, "r3", m->regs[PPC_R3], SIM_RESULT_BUFFER);
			for (number = 0;
			     number < size;
			     number++) {
				sprintf(what, "byte %u of the buffer", number);
				sim_check(name, what, sim_read(m, SIM_RESULT_BUFFER + number, 1), bytes[number]);
			}

			sim_check(name, "the byte after the buffer's aggregate", sim_read(m, SIM_RESULT_BUFFER + size, 1), 0xa5U);
		} else {
			for (number = 0;
			     number < (size + 7) / 8;
			     number++) {
				sim_aggregate_image(bytes, size, number, &image, &mask);
				sprintf(what, "r%u", 3 + number);
				sim_check_masked(name, what, m->regs[PPC_R3 + number], image, mask);
			}
		}
	}

	fixture_free(&fx);
}

/* Checks a call that returns an aggregate: the result is stored where the call says, or the callee is given the address of the buffer. */
static void
sim_aggregate_received(
	const char *name,
	const unsigned char *bytes,
	unsigned size,
	unsigned member_size,
	int plt)
{
	struct zc_buf text;
	struct fixture fx;
	struct sim *m;
	uint64_t image;
	uint64_t mask;
	unsigned number;
	unsigned members;
	int hfa;
	int hidden;
	int status;
	char what[40];

	hfa = member_size != 0 && size / member_size <= 8;
	members = member_size != 0 ? size / member_size : 0;
	hidden = !hfa && size > 16;
	zc_buf_init(&text);
	sim_aggregate_text(&text, 0, size, sim_aggregate_align(size, member_size), member_size);
	zc_buf_puts(&text, "declare func $g\nfunc $f global (i64 v1) -> void {\nb0:\n  call.blk $g(i32 5) ret A0 [v1]\n  ret\n}\n");
	zc_buf_putc(&text, 0);
	status = fixture_parse_text(&fx, (const char *)text.data, text.length - 1);
	zc_buf_free(&text);
	if (status == 0)
		status = fixture_lower(&fx, "f");

	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  in case %s: did not lower\n", name);
		fixture_free(&fx);
		return;
	}

	m = &the_sim;
	sim_start(m, &fx, plt);
	m->regs[PPC_R3] = SIM_RESULT_BUFFER;
	if (hfa) {
		for (number = 0;
		     number < members;
		     number++)
			m->result_fpr[number] = sim_member_register(bytes + number * member_size, member_size);
	} else if (hidden) {
		/* The callee writes the aggregate into the buffer it was given. */
		for (number = 0;
		     number < size;
		     number++)
			sim_write(m, SIM_RESULT_BUFFER + number, 1, bytes[number]);
	} else {
		for (number = 0;
		     number < (size + 7) / 8;
		     number++) {
			sim_aggregate_image(bytes, size, number, &image, &mask);
			m->result_gpr[number] = (image & mask) | (sim_random() & ~mask);
		}
	}

	if (sim_run(m, name) == 0) {
		sim_counts[SIM_COUNT_RETURN]++;
		CHECK_U64(m->call_count, 1);
		if (hidden) {
			sim_check(name, "the buffer given in r3", m->calls[0].gpr[0], SIM_RESULT_BUFFER);
			sim_check(name, "the argument after it", m->calls[0].gpr[1], 5);
		} else {
			sim_check(name, "the argument in r3", m->calls[0].gpr[0], 5);
		}

		for (number = 0;
		     number < size;
		     number++) {
			sprintf(what, "byte %u of the buffer", number);
			sim_check(name, what, sim_read(m, SIM_RESULT_BUFFER + number, 1), bytes[number]);
		}

		sim_check(name, "the byte after the buffer's aggregate", sim_read(m, SIM_RESULT_BUFFER + size, 1), 0xa5U);
	}

	fixture_free(&fx);
}

/* Returns aggregates of many shapes, from a function and to a caller. */
static void
test_sem_aggregate_results(void)
{
	static const unsigned hfa_sizes[][2] = {
		{ 8, 1 }, { 8, 2 }, { 8, 3 }, { 8, 4 }, { 8, 8 }, { 8, 9 },
		{ 4, 1 }, { 4, 2 }, { 4, 3 }, { 4, 4 }, { 4, 5 }, { 4, 8 }, { 4, 9 }
	};
	static const unsigned int_sizes[] = {
		1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 20, 24, 31, 32, 33, 40, 64, 65, 80
	};
	unsigned char bytes[128];
	char name[64];
	unsigned number;
	unsigned size;
	int plt;

	for (number = 0;
	     number < sizeof(hfa_sizes) / sizeof(hfa_sizes[0]);
	     number++) {
		size = hfa_sizes[number][0] * hfa_sizes[number][1];
		sim_aggregate_bytes(bytes, size, hfa_sizes[number][0], number);
		sprintf(name, "return %u x f%u", hfa_sizes[number][1], 8 * hfa_sizes[number][0]);
		sim_aggregate_returned(name, bytes, size, hfa_sizes[number][0]);
		for (plt = 0;
		     plt < SIM_MODES;
		     plt++) {
			sprintf(name, "receive %u x f%u plt=%d", hfa_sizes[number][1], 8 * hfa_sizes[number][0], plt);
			sim_aggregate_received(name, bytes, size, hfa_sizes[number][0], plt);
		}
	}

	for (number = 0;
	     number < sizeof(int_sizes) / sizeof(int_sizes[0]);
	     number++) {
		size = int_sizes[number];
		sim_aggregate_bytes(bytes, size, 0, number);
		sprintf(name, "return %u bytes", size);
		sim_aggregate_returned(name, bytes, size, 0);
		for (plt = 0;
		     plt < SIM_MODES;
		     plt++) {
			sprintf(name, "receive %u bytes plt=%d", size, plt);
			sim_aggregate_received(name, bytes, size, 0, plt);
		}
	}
}

/* Checks the TOC-relative references: loads, stores and addresses of data symbols (an offset past 32767 from the TOC pointer needs the high half adjusted for the sign of the low half), and the move of the whole with the TOC pointer. */
static void
test_sem_toc_references(void)
{
	static const char text[] =
		"object $a size 64 align 8 global zero\n"
		"object $b size 64 align 8 global zero\n"
		"func $f global (i64 v1, i32 v2, f64 v3) -> i64 {\n"
		"b0:\n"
		"  v4 = load.i64 [$a+8] align 8\n"
		"  v5 = load.i32 [$b+4] align 4\n"
		"  store.i64 [$b+16], v1 align 8\n"
		"  store.i32 [$a+20], v2 align 4\n"
		"  store.f64 [$a+24], v3 align 8\n"
		"  v6 = globaladdr $b+60000\n"
		"  store.i64 [$a+32], v6 align 8\n"
		"  v7 = globaladdr $a+40000\n"
		"  store.i64 [$a+40], v7 align 8\n"
		"  store.i32 [$a+48], v5 align 4\n"
		"  v8 = globaladdr $a+4\n"
		"  store.i64 [$a+56], v8 align 8\n"
		"  ret v4\n"
		"}\n";
	static const char address_only[] =
		"object $a size 64 align 8 global zero\n"
		"object $b size 64 align 8 global zero\n"
		"func $f global () -> i64 {\n"
		"b0:\n"
		"  v1 = globaladdr $b+60000\n"
		"  ret v1\n"
		"}\n";
	struct fixture fx;
	struct sim *m;
	uint64_t a;
	uint64_t b;
	uint64_t v1;
	uint64_t v2;
	uint64_t v3;
	unsigned trial;

	m = &the_sim;
	if (sim_prepare(&fx, text)) {
		a = SIM_SYMBOLS + (uint64_t)SIM_SYMBOL_SPACING * ir_symbol_find(&fx.module, "a");
		b = SIM_SYMBOLS + (uint64_t)SIM_SYMBOL_SPACING * ir_symbol_find(&fx.module, "b");
		for (trial = 0;
		     trial < 20;
		     trial++) {
			sim_start(m, &fx, 0);
			v1 = sim_random();
			v2 = sim_random();
			v3 = sim_double_bits(0.5 * (double)(trial + 1));
			sim_write(m, a + 8, 8, Q(0x11223344U, 0x55667788U) + trial);
			sim_write(m, b + 4, 4, 0x0badcafeU + trial);
			m->regs[PPC_R3] = v1;
			m->regs[PPC_R4] = v2;
			sim_set_float(m, 1, v3);
			if (sim_run(m, "toc references") == 0) {
				sim_counts[SIM_COUNT_TOC]++;
				sim_check("toc references", "the loaded value", m->regs[PPC_R3], Q(0x11223344U, 0x55667788U) + trial);
				sim_check("toc references", "store to b+16", sim_read(m, b + 16, 8), v1);
				sim_check("toc references", "store to a+20", sim_read(m, a + 20, 4), v2 & 0xffffffffU);
				sim_check("toc references", "store to a+24", sim_read(m, a + 24, 8), v3);
				sim_check("toc references", "address of b+60000", sim_read(m, a + 32, 8), b + 60000);
				sim_check("toc references", "address of a+40000", sim_read(m, a + 40, 8), a + 40000);
				sim_check("toc references", "the 32-bit load", sim_read(m, a + 48, 4), 0x0badcafeU + trial);
				sim_check("toc references", "address of a+4", sim_read(m, a + 56, 8), a + 4);
			}
		}
	}

	fixture_free(&fx);

	/* Everything is relative to r2: the same code loaded elsewhere (r2 moved) finds the symbols moved by as much. */
	if (sim_prepare(&fx, address_only)) {
		b = SIM_SYMBOLS + (uint64_t)SIM_SYMBOL_SPACING * ir_symbol_find(&fx.module, "b");
		for (trial = 0;
		     trial < 3;
		     trial++) {
			sim_start(m, &fx, 0);
			m->toc = SIM_TOC + 0x1000000U * trial;
			m->regs[PPC_R2] = m->toc;
			if (sim_run(m, "moved toc") == 0) {
				sim_counts[SIM_COUNT_TOC]++;
				sim_check("moved toc", "address", m->regs[PPC_R3], b + 60000 + 0x1000000U * trial);
			}
		}
	}

	fixture_free(&fx);
}

/* Lowers the function f of the IR text for a module that may go into a shared object or not; returns 1 when it is ready to run. */
static int
sim_prepare_tls(
	struct fixture *fx,
	const char *text,
	int shared)
{
	int status;

	/* The module is parsed and told what the driver would tell it before the function is lowered. */
	status = fixture_parse_text(fx, text, strlen(text));
	if (status == 0) {
		fx->module.may_be_shared = shared;
		status = fixture_lower(fx, "f");
	}

	return status == 0;
}

/*
 * Checks the address of a thread-local symbol in each model: the same variable is found whether the thread pointer
 * plus a constant, a word of the table added to the thread pointer, or the call of the dynamic model made the address,
 * with offsets that are small, negative and past 16 bits, and a load through the address reads the variable.
 *
 * The expected address is the start of the thread-local block plus the variable's place in it and the offset.
 */
static void
test_sem_tls(void)
{
	static const int64_t offsets[4] = { 0, 8, -12, 70000 };
	static const char *const model_names[3] = { "local exec", "initial exec", "general dynamic" };
	struct fixture fx;
	struct sim *m;
	char text[512];
	char name[64];
	const char *symbol_name;
	uint64_t variable;
	uint64_t block_offset;
	uint32_t symbol;
	unsigned model;
	unsigned trial;

	m = &the_sim;

	/* Each model with each offset. */
	for (model = 0;
	     model < 3;
	     model++) {
		for (trial = 0;
		     trial < 4;
		     trial++) {
			symbol_name = "t";
			if (model == 1)
				symbol_name = "e";

			sprintf(text,
				"%s\n"
				"func $f global () -> i64 {\n"
				"b0:\n"
				"  v1 = globaladdr $%s%+ld\n"
				"  ret v1\n"
				"}\n",
				model == 1 ? "declare object $e tls" : "object $t size 65536 align 8 global tls zero",
				symbol_name,
				(long)offsets[trial]);
			sprintf(name, "%s, offset %ld", model_names[model], (long)offsets[trial]);
			if (!sim_prepare_tls(&fx, text, model == 2)) {
				fixture_free(&fx);
				continue;
			}

			/* The table the linker would have made: the offset of the variable from the thread pointer, and the pair of the dynamic model. */
			symbol = ir_symbol_find(&fx.module, symbol_name);
			block_offset = (uint64_t)sim_tls_block_offset(symbol + 1);
			sim_start(m, &fx, 0);
			sim_write(m, SIM_TOC + SIM_TLS_WORD_DISTANCE + 8U * (uint64_t)symbol, 8, block_offset - SIM_TLS_BIAS);
			sim_write(m, SIM_TOC + SIM_TLS_PAIR_DISTANCE + 16U * (uint64_t)symbol, 8, 1);
			sim_write(m, SIM_TOC + SIM_TLS_PAIR_DISTANCE + 16U * (uint64_t)symbol + 8U, 8, block_offset);
			if (sim_run(m, name) == 0)
				sim_check(name, "the address", m->regs[PPC_R3], SIM_TLS_BLOCK + block_offset + (uint64_t)offsets[trial]);

			fixture_free(&fx);
		}
	}

	/* A load through the address of the variable reads the variable, in each model. */
	for (model = 0;
	     model < 3;
	     model++) {
		symbol_name = "t";
		if (model == 1)
			symbol_name = "e";

		sprintf(text,
			"%s\n"
			"func $f global () -> i32 {\n"
			"b0:\n"
			"  v1 = load.i32 [$%s+4] align 4\n"
			"  ret v1\n"
			"}\n",
			model == 1 ? "declare object $e tls" : "object $t size 65536 align 8 global tls zero",
			symbol_name);
		sprintf(name, "%s load", model_names[model]);
		if (!sim_prepare_tls(&fx, text, model == 2)) {
			fixture_free(&fx);
			continue;
		}

		symbol = ir_symbol_find(&fx.module, symbol_name);
		block_offset = (uint64_t)sim_tls_block_offset(symbol + 1);
		variable = SIM_TLS_BLOCK + block_offset;
		sim_start(m, &fx, 0);
		sim_write(m, SIM_TOC + SIM_TLS_WORD_DISTANCE + 8U * (uint64_t)symbol, 8, block_offset - SIM_TLS_BIAS);
		sim_write(m, SIM_TOC + SIM_TLS_PAIR_DISTANCE + 16U * (uint64_t)symbol, 8, 1);
		sim_write(m, SIM_TOC + SIM_TLS_PAIR_DISTANCE + 16U * (uint64_t)symbol + 8U, 8, block_offset);
		sim_write(m, variable + 4, 4, 0x600dcafeU);
		if (sim_run(m, name) == 0)
			sim_check(name, "the loaded value", m->regs[PPC_R3], 0x600dcafeU);

		fixture_free(&fx);
	}
}

/* Checks the calls through a pointer and the TOC pointer: the address goes to r12 and the count register, r2 is saved in the TOC word of the frame before the call and loaded back after it, so a reference to a global after the call still finds it; the same after a direct call, whose nop the linker may rewrite. */
static void
test_sem_indirect_calls(void)
{
	static const char through_memory[] =
		"object $fp size 16 align 8 global zero\n"
		"func $f global (i64 v1) -> i64 {\n"
		"b0:\n"
		"  v2 = load.i64 [$fp] align 8\n"
		"  v3 = call.i64 v2(i64 v1)\n"
		"  v4 = load.i64 [$fp+8] align 8\n"
		"  ret v4\n"
		"}\n";
	static const char by_address[] =
		"object $fp size 16 align 8 global zero\n"
		"declare func $callee\n"
		"func $f global (i64 v1) -> i64 {\n"
		"b0:\n"
		"  v2 = globaladdr $callee\n"
		"  v3 = call.i64 v2(i64 v1)\n"
		"  v4 = load.i64 [$fp+8] align 8\n"
		"  ret v4\n"
		"}\n";
	static const char direct[] =
		"object $fp size 16 align 8 global zero\n"
		"declare func $callee\n"
		"func $f global (i64 v1) -> i64 {\n"
		"b0:\n"
		"  call.void $callee(i64 v1)\n"
		"  v2 = load.i64 [$fp+8] align 8\n"
		"  call.void $callee(i64 v2)\n"
		"  v3 = load.i64 [$fp+8] align 8\n"
		"  ret v3\n"
		"}\n";
	struct fixture fx;
	struct sim *m;
	uint64_t fp;
	uint64_t pointer;
	uint64_t callee;
	unsigned trial;
	int plt;
	char name[48];

	m = &the_sim;
	if (sim_prepare(&fx, through_memory)) {
		fp = SIM_SYMBOLS + (uint64_t)SIM_SYMBOL_SPACING * ir_symbol_find(&fx.module, "fp");
		for (plt = 0;
		     plt < SIM_MODES;
		     plt++) {
			for (trial = 0;
			     trial < 8;
			     trial++) {
				sprintf(name, "call through a pointer plt=%d trial %u", plt, trial);
				sim_start(m, &fx, plt);
				pointer = Q(0x4000U + trial, 0x12345000U + 16 * trial);
				sim_write(m, fp, 8, pointer);
				sim_write(m, fp + 8, 8, Q(0xfeed0000U + trial, 0x0000beefU));
				m->regs[PPC_R3] = Q(0x600dU, 0xf00d0000U + trial);
				m->result_gpr[0] = 77;
				if (sim_run(m, name) == 0) {
					sim_counts[SIM_COUNT_INDIRECT]++;
					CHECK_U64(m->call_count, 1);
					sim_check(name, "the target", m->calls[0].target, pointer);
					sim_check(name, "r3 at the call", m->calls[0].gpr[0], Q(0x600dU, 0xf00d0000U + trial));
					sim_check(name, "the result", m->regs[PPC_R3], Q(0xfeed0000U + trial, 0x0000beefU));
				}
			}
		}
	}

	fixture_free(&fx);

	/* The address of a function is made through the TOC and goes to r12 like any other. */
	if (sim_prepare(&fx, by_address)) {
		fp = SIM_SYMBOLS + (uint64_t)SIM_SYMBOL_SPACING * ir_symbol_find(&fx.module, "fp");
		callee = SIM_SYMBOLS + (uint64_t)SIM_SYMBOL_SPACING * ir_symbol_find(&fx.module, "callee");
		sim_start(m, &fx, 0);
		sim_write(m, fp + 8, 8, Q(0x1234U, 0x5678U));
		m->regs[PPC_R3] = 9;
		if (sim_run(m, "call by address") == 0) {
			sim_counts[SIM_COUNT_INDIRECT]++;
			sim_check("call by address", "the target", m->calls[0].target, callee);
			sim_check("call by address", "the result", m->regs[PPC_R3], Q(0x1234U, 0x5678U));
		}
	}

	fixture_free(&fx);

	/* Two direct calls and a global between and after them. */
	if (sim_prepare(&fx, direct)) {
		fp = SIM_SYMBOLS + (uint64_t)SIM_SYMBOL_SPACING * ir_symbol_find(&fx.module, "fp");
		for (plt = 0;
		     plt < SIM_MODES;
		     plt++) {
			sprintf(name, "direct calls and a global plt=%d", plt);
			sim_start(m, &fx, plt);
			sim_write(m, fp + 8, 8, Q(0x4321U, 0x8765U));
			m->regs[PPC_R3] = 31;
			if (sim_run(m, name) == 0) {
				sim_counts[SIM_COUNT_DIRECT]++;
				CHECK_U64(m->call_count, 2);
				sim_check(name, "the first argument", m->calls[0].gpr[0], 31);
				sim_check(name, "the second argument", m->calls[1].gpr[0], Q(0x4321U, 0x8765U));
				sim_check(name, "the result", m->regs[PPC_R3], Q(0x4321U, 0x8765U));
			}
		}
	}

	fixture_free(&fx);
}

/*
 * Checks the fetch of variable arguments: the words of r4 to r10 saved in the
 * home of the save area, a 32-bit value at the low end of its doubleword, a
 * double as its bits, an aggregate aligned to 16 bytes starting on an even
 * doubleword, a floating aggregate that the unnamed part passes in general
 * registers, and the doublewords after the eighth in the save area.
 */
static void
test_sem_variable_arguments(void)
{
	static const char *const mixed[] = {
		"agg A0 size 16 align 16 leaves 0:i64 8:i64",
		"agg A1 size 16 align 8 leaves 0:f64 8:f64",
		"func $f global (i64 v1, ...) -> void {",
		"  slot s0 size 8 align 8 taken",
		"  slot s1 size 16 align 16 taken",
		"  slot s2 size 16 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = slotaddr s1",
		"  v4 = slotaddr s2",
		"  vastart [v2]",
		"  v5 = vaarg.i32 [v2]",
		"  v6 = vaarg.i64 [v2]",
		"  v7 = vaarg.f64 [v2]",
		"  v8 = vaarg.i32 [v2]",
		"  vaarg.blk A0 [v2], [v3]",
		"  v9 = vaarg.i64 [v2]",
		"  v10 = vaarg.f64 [v2]",
		"  vaarg.blk A1 [v2], [v4]",
		"  store.i32 [v1+0], v5 align 4",
		"  store.i64 [v1+8], v6 align 8",
		"  store.f64 [v1+16], v7 align 8",
		"  store.i32 [v1+24], v8 align 4",
		"  v11 = load.i64 [v3+0] align 8",
		"  store.i64 [v1+32], v11 align 8",
		"  v12 = load.i64 [v3+8] align 8",
		"  store.i64 [v1+40], v12 align 8",
		"  store.i64 [v1+48], v9 align 8",
		"  store.f64 [v1+56], v10 align 8",
		"  v13 = load.i64 [v4+0] align 8",
		"  store.i64 [v1+64], v13 align 8",
		"  v14 = load.i64 [v4+8] align 8",
		"  store.i64 [v1+72], v14 align 8",
		"  vaend [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char single[] =
		"func $f global (i64 v1, ...) -> void {\n"
		"  slot s0 size 8 align 8 taken\n"
		"b0:\n"
		"  v2 = slotaddr s0\n"
		"  vastart [v2]\n"
		"  v3 = vaarg.f32 [v2]\n"
		"  store.f32 [v1+0], v3 align 4\n"
		"  v4 = vaarg.i32 [v2]\n"
		"  store.i32 [v1+8], v4 align 4\n"
		"  ret\n"
		"}\n";
	static const char many_named[] =
		"func $f global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, i64 v9, ...) -> void {\n"
		"  slot s0 size 8 align 8 taken\n"
		"b0:\n"
		"  v10 = slotaddr s0\n"
		"  vastart [v10]\n"
		"  v11 = vaarg.i64 [v10]\n"
		"  v12 = vaarg.f64 [v10]\n"
		"  v13 = vaarg.i32 [v10]\n"
		"  store.i64 [v1+0], v11 align 8\n"
		"  store.f64 [v1+8], v12 align 8\n"
		"  store.i32 [v1+16], v13 align 4\n"
		"  store.i64 [v1+24], v9 align 8\n"
		"  ret\n"
		"}\n";
	static const char call_many[] =
		"declare func $g\n"
		"func $f global (i64 v1) -> void {\n"
		"b0:\n"
		"  call.void $g(i64 v1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8, i64 9, i64 10) fixed 1 variadic\n"
		"  ret\n"
		"}\n";
	struct fixture fx;
	struct sim *m;
	uint64_t out;
	uint64_t garbage;
	uint64_t f1;
	uint64_t f2;
	unsigned trial;
	unsigned number;

	m = &the_sim;
	out = SIM_DATA + 0x400U;

	/* v1 is r3; the i32 is r4 (low word), the i64 r5, the double r6, the i32 r7, the aggregate of 16 bytes aligned to 16 skips r8 and takes r9 and r10, the i64 and the double are doublewords 8 and 9 of the save area, the floating aggregate doublewords 10 and 11. */
	if (sim_prepare_lines(&fx, mixed)) {
		for (trial = 0;
		     trial < 10;
		     trial++) {
			sim_start(m, &fx, 0);
			garbage = sim_random();
			f1 = sim_double_bits(2.5 * (double)(trial + 1));
			f2 = sim_double_bits(-8.25 * (double)(trial + 1));
			m->regs[PPC_R3] = out;
			m->regs[PPC_R4] = (garbage & Q(0xffffffffU, 0)) | (0x11223344U + trial);
			m->regs[PPC_R5] = Q(0x01020304U, 0x05060708U) + trial;
			m->regs[PPC_R6] = f1;
			m->regs[PPC_R7] = (garbage & Q(0xffffffffU, 0)) | (0x55667788U + trial);
			m->regs[PPC_R8] = Q(0xbadbadU, 0xbadbadU);
			m->regs[PPC_R9] = Q(0xa0a1a2a3U, 0xa4a5a6a7U) + trial;
			m->regs[PPC_R10] = Q(0xb0b1b2b3U, 0xb4b5b6b7U) + trial;
			sim_write(m, SIM_CALLER + 32 + 64, 8, Q(0x99U, 0x88U) + trial);
			sim_write(m, SIM_CALLER + 32 + 72, 8, f2);
			sim_write(m, SIM_CALLER + 32 + 80, 8, Q(0xc0c1c2c3U, 0xc4c5c6c7U) + trial);
			sim_write(m, SIM_CALLER + 32 + 88, 8, Q(0xd0d1d2d3U, 0xd4d5d6d7U) + trial);
			if (sim_run(m, "variable arguments") == 0) {
				sim_counts[SIM_COUNT_VARIADIC]++;
				sim_check("variable arguments", "the 32-bit value", sim_read(m, out + 0, 4), 0x11223344U + trial);
				sim_check("variable arguments", "the 64-bit value", sim_read(m, out + 8, 8), Q(0x01020304U, 0x05060708U) + trial);
				sim_check("variable arguments", "the double", sim_read(m, out + 16, 8), f1);
				sim_check("variable arguments", "the second 32-bit value", sim_read(m, out + 24, 4), 0x55667788U + trial);
				sim_check("variable arguments", "the aligned aggregate, first half", sim_read(m, out + 32, 8), Q(0xa0a1a2a3U, 0xa4a5a6a7U) + trial);
				sim_check("variable arguments", "the aligned aggregate, second half", sim_read(m, out + 40, 8), Q(0xb0b1b2b3U, 0xb4b5b6b7U) + trial);
				sim_check("variable arguments", "the 64-bit value of the save area", sim_read(m, out + 48, 8), Q(0x99U, 0x88U) + trial);
				sim_check("variable arguments", "the double of the save area", sim_read(m, out + 56, 8), f2);
				sim_check("variable arguments", "the floating aggregate, first half", sim_read(m, out + 64, 8), Q(0xc0c1c2c3U, 0xc4c5c6c7U) + trial);
				sim_check("variable arguments", "the floating aggregate, second half", sim_read(m, out + 72, 8), Q(0xd0d1d2d3U, 0xd4d5d6d7U) + trial);
			}
		}
	}

	fixture_free(&fx);

	/* A float is fetched as a double and rounded; the next value is the next doubleword. */
	if (sim_prepare(&fx, single)) {
		for (trial = 0;
		     trial < 10;
		     trial++) {
			sim_start(m, &fx, 0);
			m->regs[PPC_R3] = out;
			m->regs[PPC_R4] = sim_double_bits(1.625 * (double)(trial + 1));
			m->regs[PPC_R5] = (sim_random() & Q(0xffffffffU, 0)) | (0x7f000000U + trial);
			if (sim_run(m, "variable float") == 0) {
				sim_counts[SIM_COUNT_VARIADIC]++;
				sim_check("variable float", "the float", sim_read(m, out, 4), sim_float_bits((float)(1.625 * (double)(trial + 1))));
				sim_check("variable float", "the word after it", sim_read(m, out + 8, 4), 0x7f000000U + trial);
			}
		}
	}

	fixture_free(&fx);

	/* Nine named parameters fill r3 to r10 and the first doubleword of the save area; the unnamed ones follow in the save area. */
	if (sim_prepare(&fx, many_named)) {
		sim_start(m, &fx, 0);
		m->regs[PPC_R3] = out;
		for (number = 1;
		     number < 8;
		     number++)
			m->regs[PPC_R3 + number] = Q(0x100U, number);

		sim_write(m, SIM_CALLER + 32 + 64, 8, Q(0x7777U, 0x9999U));
		sim_write(m, SIM_CALLER + 32 + 72, 8, Q(0x4a7aU, 0x1111U));
		sim_write(m, SIM_CALLER + 32 + 80, 8, Q(0x4123U, 0x4567U));
		sim_write(m, SIM_CALLER + 32 + 88, 8, Q(0xabcdU, 0xef01U));
		if (sim_run(m, "variable arguments after nine named") == 0) {
			sim_counts[SIM_COUNT_VARIADIC]++;
			sim_check("variable arguments after nine named", "the first", sim_read(m, out, 8), Q(0x4a7aU, 0x1111U));
			sim_check("variable arguments after nine named", "the second", sim_read(m, out + 8, 8), Q(0x4123U, 0x4567U));
			sim_check("variable arguments after nine named", "the third", sim_read(m, out + 16, 4), 0xef01U);
			sim_check("variable arguments after nine named", "the ninth named", sim_read(m, out + 24, 8), Q(0x7777U, 0x9999U));
		}
	}

	fixture_free(&fx);

	/* A variable argument call with ten integers: eight in registers and two in the save area. */
	if (sim_prepare(&fx, call_many)) {
		for (number = 0;
		     number < SIM_MODES;
		     number++) {
			sim_start(m, &fx, (int)number);
			m->regs[PPC_R3] = Q(0x5U, 0x6U);
			if (sim_run(m, "variable argument call") == 0) {
				sim_counts[SIM_COUNT_VARIADIC]++;
				sim_check("variable argument call", "r3", m->calls[0].gpr[0], Q(0x5U, 0x6U));
				for (trial = 1;
				     trial < 8;
				     trial++)
					sim_check("variable argument call", "a register", m->calls[0].gpr[trial], trial + 1);

				sim_check("variable argument call", "doubleword 8", m->calls[0].psa[8], 9);
				sim_check("variable argument call", "doubleword 9", m->calls[0].psa[9], 10);
			}
		}
	}

	fixture_free(&fx);
}

/* Checks a parameter list so long that the displacements of the save area outgrow 16 bits: 4200 parameters, and a call with 4200 arguments. */
static void
test_sem_long_lists(void)
{
	enum { COUNT = 4200 };
	struct zc_buf text;
	struct fixture fx;
	struct sim *m;
	unsigned number;
	int status;
	int plt;
	char piece[48];

	m = &the_sim;

	/* The last parameter is doubleword 4199 of the save area of the caller, and so is the ninth at doubleword 8. */
	zc_buf_init(&text);
	zc_buf_puts(&text, "func $f global (");
	for (number = 1;
	     number <= COUNT;
	     number++) {
		sprintf(piece, "%si64 v%u", number == 1 ? "" : ", ", number);
		zc_buf_puts(&text, piece);
	}

	sprintf(piece, ") -> i64 {\nb0:\n  ret v%u\n}\n", (unsigned)COUNT);
	zc_buf_puts(&text, piece);
	zc_buf_putc(&text, 0);
	status = fixture_parse_text(&fx, (const char *)text.data, text.length - 1);
	zc_buf_free(&text);
	if (status == 0)
		status = fixture_lower(&fx, "f");

	CHECK_I64(status, 0);
	if (status == 0) {
		sim_start(m, &fx, 0);
		for (number = 0;
		     number < COUNT;
		     number++)
			sim_set_doubleword(m, number, Q(0x5000U, number));

		if (sim_run(m, "long parameter list") == 0) {
			sim_counts[SIM_COUNT_LONG]++;
			sim_check("long parameter list", "the last parameter", m->regs[PPC_R3], Q(0x5000U, COUNT - 1));
		}
	}

	fixture_free(&fx);

	/* The arguments after the eighth are stored at 32 + 8 * number above the stack pointer. */
	zc_buf_init(&text);
	zc_buf_puts(&text, "declare func $g\nfunc $f global (i64 v1) -> void {\nb0:\n  call.void $g(");
	for (number = 1;
	     number <= COUNT;
	     number++) {
		sprintf(piece, "%si64 %u", number == 1 ? "" : ", ", 1000 + number);
		zc_buf_puts(&text, piece);
	}

	zc_buf_puts(&text, ")\n  ret\n}\n");
	zc_buf_putc(&text, 0);
	status = fixture_parse_text(&fx, (const char *)text.data, text.length - 1);
	zc_buf_free(&text);
	if (status == 0)
		status = fixture_lower(&fx, "f");

	CHECK_I64(status, 0);
	if (status == 0) {
		for (plt = 0;
		     plt < SIM_MODES;
		     plt++) {
			sim_start(m, &fx, plt);
			if (sim_run(m, "long argument list") == 0) {
				sim_counts[SIM_COUNT_LONG]++;
				for (number = 0;
				     number < 8;
				     number++)
					sim_check("long argument list", "a register", m->calls[0].gpr[number], 1001 + number);

				for (number = 8;
				     number < COUNT;
				     number++) {
					if (sim_read(m, SIM_FRAME + 32 + 8 * (uint64_t)number, 8) != 1001 + number) {
						sim_check("long argument list", "an argument", sim_read(m, SIM_FRAME + 32 + 8 * (uint64_t)number, 8), 1001 + number);
						break;
					}

					CHECK(1);
				}
			}
		}
	}

	fixture_free(&fx);
}

/* The kinds of parameter of the generated signatures: scalars, then the shapes of aggregates below. */
#define SIM_SCALAR_KINDS	9U

/* The aggregates of the generated signatures: size and member size (0 for none floating). */
static const unsigned sim_shapes[][2] = {
	{ 16, 8 }, { 16, 4 }, { 12, 4 }, { 64, 8 }, { 3, 0 }, { 12, 0 }, { 16, 0 }, { 24, 0 },
	{ 72, 8 }, { 5, 0 }, { 8, 8 }, { 4, 4 }, { 8, 0 }, { 32, 4 }
};

#define SIM_SHAPE_COUNT		(sizeof(sim_shapes) / sizeof(sim_shapes[0]))

/* The most parameters of a generated signature, and the most places (registers and doublewords) of them. */
#define SIM_ARG_LIMIT		12U
#define SIM_ITEM_LIMIT		96U
#define SIM_DW_LIMIT		30U

/* One place of a generated call: a floating register or a doubleword (a register or a place of the save area). */
struct sim_item {
	int is_float;
	unsigned index;
	uint64_t expected;
	uint64_t mask;
	uint64_t input;
};

/* The names of the scalar kinds in the IR. */
static const char *const sim_scalar_names[SIM_SCALAR_KINDS] = {
	"i8", "i8", "i16", "i16", "i32", "i32", "i64", "f32", "f64"
};

/*
 * Makes one signature from a seed, calls a function of it that passes every
 * parameter on to another, and checks every register and doubleword of the
 * call against the rules of the ELF V2 ABI written in the test (one
 * doubleword at a time; a floating scalar takes the next floating register
 * while there is one, else a doubleword; the members of a homogeneous
 * floating aggregate each take the next floating register while there is
 * one).  The function's own entry reads the same places, so a wrong entry
 * would pass on wrong values.
 */
static void
sim_random_signature(
	unsigned seed,
	int plt)
{
	struct sim_item items[SIM_ITEM_LIMIT];
	unsigned kinds[SIM_ARG_LIMIT];
	unsigned shape_of[SIM_ARG_LIMIT];
	unsigned char extensions[SIM_ARG_LIMIT];
	unsigned char bytes[SIM_ARG_LIMIT][80];
	unsigned slot_of[SIM_ARG_LIMIT];
	unsigned index_of[SIM_SHAPE_COUNT];
	unsigned used;
	struct zc_buf text;
	struct fixture fx;
	struct sim *m;
	uint64_t state;
	uint64_t value;
	uint64_t image;
	uint64_t mask;
	uint64_t actual;
	unsigned count;
	unsigned arg;
	unsigned number;
	unsigned dw;
	unsigned fr;
	unsigned item_count;
	unsigned slots;
	unsigned shape;
	unsigned size;
	unsigned member_size;
	unsigned members;
	unsigned doublewords;
	unsigned total;
	unsigned member_double;
	unsigned kind;
	int hfa;
	int status;
	int is_hfa_register;
	char name[64];
	char what[48];

	state = Q(0x9e3779b9U, 0x7f4a7c15U) + (uint64_t)seed * Q(0x1000193U, 0x85ebca6bU);
	next_random(&state);
	next_random(&state);
	sim_state = state;

	/* The kinds: up to twelve parameters, mostly scalars, with the doublewords kept within what the machine records. */
	count = 1 + (unsigned)(sim_random() % SIM_ARG_LIMIT);
	slots = 0;
	total = 0;
	for (arg = 0;
	     arg < count;
	     arg++) {
		kind = (unsigned)(sim_random() % (SIM_SCALAR_KINDS + 5U));
		if (kind >= SIM_SCALAR_KINDS && sim_random() % 2 == 0)
			kind = (unsigned)(sim_random() % SIM_SCALAR_KINDS);

		if (kind >= SIM_SCALAR_KINDS) {
			shape = (unsigned)(sim_random() % SIM_SHAPE_COUNT);
			if (total + (sim_shapes[shape][0] + 7) / 8 > SIM_DW_LIMIT)
				kind = 6;
			else
				total += (sim_shapes[shape][0] + 7) / 8;
		}

		if (kind < SIM_SCALAR_KINDS) {
			total++;
			shape_of[arg] = 0;
		} else {
			shape_of[arg] = shape;
			kind = SIM_SCALAR_KINDS;
		}

		kinds[arg] = kind;
		extensions[arg] = 0;
		if (kind < 6)
			extensions[arg] = (unsigned char)((kind % 2) == 0 ? 1 : 2);
	}

	/* The text: the aggregates used (numbered in the order of their first use), then f with the parameters and a call of g with them. */
	zc_buf_init(&text);
	used = 0;
	for (number = 0;
	     number < SIM_SHAPE_COUNT;
	     number++)
		index_of[number] = SIM_SHAPE_COUNT;

	for (arg = 0;
	     arg < count;
	     arg++) {
		if (kinds[arg] == SIM_SCALAR_KINDS && index_of[shape_of[arg]] == SIM_SHAPE_COUNT) {
			index_of[shape_of[arg]] = used;
			used++;
		}
	}

	for (number = 0;
	     number < used;
	     number++) {
		for (shape = 0;
		     shape < SIM_SHAPE_COUNT;
		     shape++) {
			if (index_of[shape] == number)
				sim_aggregate_text(&text, number, sim_shapes[shape][0], sim_aggregate_align(sim_shapes[shape][0], sim_shapes[shape][1]), sim_shapes[shape][1]);
		}
	}

	zc_buf_puts(&text, "declare func $g\nfunc $f global (");
	for (arg = 0;
	     arg < count;
	     arg++) {
		zc_buf_puts(&text, arg == 0 ? "" : ", ");
		if (kinds[arg] < SIM_SCALAR_KINDS) {
			zc_buf_printf(&text, "%s v%u", sim_scalar_names[kinds[arg]], arg + 1);
		} else {
			slot_of[arg] = slots;
			zc_buf_printf(&text, "blk A%u s%u", index_of[shape_of[arg]], slots);
			slots++;
		}
	}

	zc_buf_puts(&text, ") -> void {\n");
	for (arg = 0;
	     arg < count;
	     arg++) {
		if (kinds[arg] == SIM_SCALAR_KINDS)
			zc_buf_printf(&text, "  slot s%u size %u align %u taken\n", slot_of[arg], sim_shapes[shape_of[arg]][0], sim_aggregate_align(sim_shapes[shape_of[arg]][0], sim_shapes[shape_of[arg]][1]));
	}

	zc_buf_puts(&text, "b0:\n");
	for (arg = 0;
	     arg < count;
	     arg++) {
		if (kinds[arg] == SIM_SCALAR_KINDS)
			zc_buf_printf(&text, "  v%u = slotaddr s%u\n", count + 1 + slot_of[arg], slot_of[arg]);
	}

	zc_buf_puts(&text, "  call.void $g(");
	for (arg = 0;
	     arg < count;
	     arg++) {
		zc_buf_puts(&text, arg == 0 ? "" : ", ");
		if (kinds[arg] < SIM_SCALAR_KINDS)
			zc_buf_printf(&text, "%s v%u", sim_scalar_names[kinds[arg]], arg + 1);
		else
			zc_buf_printf(&text, "blk A%u v%u", index_of[shape_of[arg]], count + 1 + slot_of[arg]);
	}

	zc_buf_puts(&text, ")\n  ret\n}\n");
	zc_buf_putc(&text, 0);
	sprintf(name, "signature %u plt=%d", seed, plt);
	status = fixture_parse_text(&fx, (const char *)text.data, text.length - 1);
	if (status == 0) {
		const struct ir_func *func;
		struct ir_block *block;
		struct ir_inst *inst;
		uint32_t index;

		func = fixture_function(&fx, "f");
		block = func == NULL ? NULL : ir_block_at(func, 0);
		for (index = 0;
		     block != NULL && index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->call == NULL)
				continue;

			for (number = 0;
			     number < count && number < inst->call->arg_count;
			     number++) {
				if (extensions[number] == 1)
					inst->call->args[number].ext = IR_EXT_SIGN;
				else if (extensions[number] == 2)
					inst->call->args[number].ext = IR_EXT_ZERO;
			}

			break;
		}

		status = fixture_lower(&fx, "f");
	}

	if (status != 0) {
		printf("  in case %s: did not lower:\n%s", name, (const char *)text.data);
		CHECK_I64(status, 0);
		zc_buf_free(&text);
		fixture_free(&fx);
		return;
	}

	zc_buf_free(&text);

	/* The places of every parameter by the rules, with the values the entry gets and the call must pass. */
	item_count = 0;
	dw = 0;
	fr = 1;
	for (arg = 0;
	     arg < count;
	     arg++) {
		kind = kinds[arg];
		if (kind < 7) {
			/* An integer: the whole doubleword, widened by the type of the parameter. */
			value = sim_random();
			items[item_count].is_float = 0;
			items[item_count].index = dw;
			items[item_count].input = value;
			items[item_count].mask = ~(uint64_t)0;
			if (kind == 6)
				items[item_count].expected = value;
			else if (extensions[arg] == 1)
				items[item_count].expected = (uint64_t)sim_sext(value, kind < 2 ? 8 : (kind < 4 ? 16 : 32));
			else
				items[item_count].expected = value & ((kind < 2 ? (uint64_t)0xff : (kind < 4 ? (uint64_t)0xffff : (uint64_t)0xffffffffU)));

			item_count++;
			dw++;
		} else if (kind < SIM_SCALAR_KINDS) {
			/* A floating scalar: the next floating register, else a doubleword (a float at its low end). */
			if (kind == 7)
				value = sim_double_bits((double)(0.375f * (float)(1 + sim_random() % 100)));
			else
				value = sim_double_bits(0.0625 * (double)(1 + sim_random() % 1000));

			items[item_count].is_float = fr <= 13;
			if (fr <= 13) {
				items[item_count].index = fr;
				items[item_count].expected = value;
				items[item_count].input = value;
				items[item_count].mask = ~(uint64_t)0;
				fr++;
			} else if (kind == 7) {
				items[item_count].index = dw;
				items[item_count].expected = sim_float_bits((float)sim_bits_double(value));
				items[item_count].mask = 0xffffffffU;
				items[item_count].input = (sim_random() & Q(0xffffffffU, 0)) | items[item_count].expected;
			} else {
				items[item_count].index = dw;
				items[item_count].expected = value;
				items[item_count].mask = ~(uint64_t)0;
				items[item_count].input = value;
			}

			item_count++;
			dw++;
		} else {
			/* An aggregate. */
			size = sim_shapes[shape_of[arg]][0];
			member_size = sim_shapes[shape_of[arg]][1];
			sim_aggregate_bytes(bytes[arg], size, member_size, seed + arg);
			if (member_size == 0) {
				for (number = 0;
				     number < size;
				     number++)
					bytes[arg][number] = (unsigned char)(sim_random() & 0xffU);
			}

			hfa = member_size != 0 && size / member_size <= 8;
			members = member_size != 0 ? size / member_size : 0;
			doublewords = (size + 7) / 8;
			for (number = 0;
			     number < doublewords;
			     number++) {
				is_hfa_register = 0;
				if (hfa) {
					/* A doubleword of an HFA is passed whole if any member in it found no floating register. */
					is_hfa_register = 1;
					for (member_double = 0;
					     member_double < members;
					     member_double++) {
						if ((member_size == 8 ? member_double : member_double / 2) == number && fr + member_double > 13)
							is_hfa_register = 0;
					}
				}

				if (is_hfa_register)
					continue;

				sim_aggregate_image(bytes[arg], size, number, &image, &mask);
				items[item_count].is_float = 0;
				items[item_count].index = dw + number;
				items[item_count].expected = image;
				items[item_count].mask = mask;
				items[item_count].input = (image & mask) | (sim_random() & ~mask);
				item_count++;
			}

			for (number = 0;
			     hfa && number < members;
			     number++) {
				if (fr + number > 13)
					continue;

				items[item_count].is_float = 1;
				items[item_count].index = fr + number;
				items[item_count].expected = sim_member_register(bytes[arg] + number * member_size, member_size);
				items[item_count].mask = ~(uint64_t)0;
				items[item_count].input = items[item_count].expected;
				item_count++;
			}

			if (hfa)
				fr += members;

			dw += doublewords;
		}
	}

	m = &the_sim;
	sim_start(m, &fx, plt);
	for (number = 0;
	     number < item_count;
	     number++) {
		if (items[number].is_float)
			sim_set_float(m, items[number].index, items[number].input);
		else
			sim_set_doubleword(m, items[number].index, items[number].input);
	}

	if (sim_run(m, name) == 0) {
		sim_counts[SIM_COUNT_RANDOM]++;
		CHECK_U64(m->call_count, 1);
		for (number = 0;
		     number < item_count;
		     number++) {
			if (items[number].is_float) {
				sprintf(what, "f%u", items[number].index);
				actual = m->calls[0].fpr[items[number].index - 1];
			} else {
				sprintf(what, "doubleword %u", items[number].index);
				actual = sim_call_doubleword(&m->calls[0], items[number].index);
			}

			sim_check_masked(name, what, actual, items[number].expected, items[number].mask);
		}

		/* The slots of the aggregate parameters hold their bytes. */
		for (arg = 0;
		     arg < count;
		     arg++) {
			if (kinds[arg] != SIM_SCALAR_KINDS)
				continue;

			size = sim_shapes[shape_of[arg]][0];
			for (number = 0;
			     number < size;
			     number++) {
				sprintf(what, "byte %u of the slot %u", number, slot_of[arg]);
				sim_check(name, what, sim_read(m, SIM_SLOTS + (uint64_t)SIM_SLOT_SPACING * slot_of[arg] + number, 1), bytes[arg][number]);
			}
		}
	}

	fixture_free(&fx);
}

/* Generated signatures, each with direct calls straight and through a PLT stub. */
static void
test_sem_random_signatures(void)
{
	unsigned seed;

	for (seed = 1;
	     seed <= 400;
	     seed++) {
		sim_random_signature(seed, 0);
		sim_random_signature(seed, 1);
	}
}

/* The address of the object the atomic programs work on, and of the place that holds the expected value. */
#define SIM_ATOMIC_OBJECT	(SIM_DATA + 0x100U)
#define SIM_ATOMIC_EXPECTED	(SIM_DATA + 0x200U)

/* The values the atomic programs are tried with: the edges of the word and of the doubleword. */
static const uint64_t sim_atomic_values[] = {
	0, 1, 2, 0x7fffffffU, 0x80000000U, 0xffffffffU, Q(1, 0), Q(0x7fffffffU, 0xffffffffU),
	Q(0x80000000U, 0), Q(0xffffffffU, 0xffffffffU), Q(0x12345678U, 0x9abcdef0U), Q(0xfedcba98U, 0x76543210U)
};

#define SIM_ATOMIC_COUNT	(sizeof(sim_atomic_values) / sizeof(sim_atomic_values[0]))

/* Returns what a function that returns a value of the size has in r3 for it: a byte, a halfword and a word are sign extended, a doubleword is whole. */
static uint64_t
sim_atomic_result(
	uint64_t value,
	unsigned size)
{
	if (size == 1)
		return (uint64_t)sim_sext(value, 8);

	if (size == 2)
		return (uint64_t)sim_sext(value, 16);

	if (size == 4)
		return (uint64_t)sim_sext(value, 32);

	return value;
}

/* Returns the value a read-modify-write stores at the size, as C computes it. */
static uint64_t
sim_atomic_apply(
	unsigned operation,
	uint64_t old_value,
	uint64_t operand,
	unsigned size)
{
	uint64_t result;

	switch (operation) {
	case 0:
		result = operand;
		break;
	case 1:
		result = old_value + operand;
		break;
	case 2:
		result = old_value - operand;
		break;
	case 3:
		result = old_value & operand;
		break;
	case 4:
		result = old_value | operand;
		break;
	default:
		result = old_value ^ operand;
		break;
	}

	if (size != 8)
		result &= ((uint64_t)1 << (8 * size)) - 1;

	return result;
}

/* Checks the six read-modify-writes of every size on every pair of values: the old value is the result and the memory holds what C computes. */
static void
test_sem_atomic_update(void)
{
	static const char *const operation_names[6] = { "xchg", "add", "sub", "and", "or", "xor" };
	static const char *const used_orders[3] = { "relaxed", "acq_rel", "seq_cst" };
	static const char *const types[4] = { "i8", "i16", "i32", "i64" };
	static const unsigned sizes[4] = { 1, 2, 4, 8 };
	char text[512];
	char name[64];
	struct fixture fx;
	struct sim *m;
	unsigned type;
	unsigned operation;
	unsigned order;
	unsigned first;
	unsigned second;
	uint64_t old_value;
	uint64_t operand;
	uint64_t mask;

	m = &the_sim;
	for (type = 0;
	     type < 4;
	     type++) {
		mask = Q(0xffffffffU, 0xffffffffU);
		if (sizes[type] != 8)
			mask = ((uint64_t)1 << (8 * sizes[type])) - 1;

		for (operation = 0;
		     operation < 6;
		     operation++) {
			for (order = 0;
			     order < 3;
			     order++) {
				sprintf(text, "func $f global (i64 v1, %s v2) -> %s {\nb0:\n  v3 = atomic.rmw.%s.%s [v1], v2 %s\n  ret v3\n}\n", types[type], types[type], operation_names[operation], types[type], used_orders[order]);
				sprintf(name, "update %s %s %s", operation_names[operation], types[type], used_orders[order]);
				if (!sim_prepare(&fx, text)) {
					fixture_free(&fx);
					continue;
				}

				for (first = 0;
				     first < SIM_ATOMIC_COUNT;
				     first++) {
					for (second = 0;
					     second < SIM_ATOMIC_COUNT;
					     second++) {
						old_value = sim_atomic_values[first] & mask;
						operand = sim_atomic_values[second];
						sim_start(m, &fx, 0);
						sim_write(m, SIM_ATOMIC_OBJECT, sizes[type], old_value);
						sim_write(m, SIM_ATOMIC_OBJECT + 8, 8, Q(0x55aa55aaU, 0x55aa55aaU));
						sim_set_doubleword(m, 0, SIM_ATOMIC_OBJECT);
						sim_set_doubleword(m, 1, operand);
						if (sim_run(m, name) != 0)
							continue;

						/* The result is the old value, the object holds the new one, and its neighbour is as it was. */
						sim_check(name, "the old value", m->regs[PPC_R3], sim_atomic_result(old_value, sizes[type]));
						sim_check(name, "the object", sim_read(m, SIM_ATOMIC_OBJECT, sizes[type]), sim_atomic_apply(operation, old_value, operand, sizes[type]));
						sim_check(name, "the neighbour", sim_read(m, SIM_ATOMIC_OBJECT + 8, 8), Q(0x55aa55aaU, 0x55aa55aaU));
					}
				}

				fixture_free(&fx);
			}
		}
	}
}

/* Checks the compare-and-exchange of every size: on a match the new value is stored and the place of the expected one is left; on a mismatch the value found goes there. */
static void
test_sem_atomic_cmpxchg(void)
{
	static const char *const used_orders[3] = { "relaxed", "acq_rel", "seq_cst" };
	static const char *const types[4] = { "i8", "i16", "i32", "i64" };
	static const unsigned sizes[4] = { 1, 2, 4, 8 };
	char text[512];
	char name[64];
	struct fixture fx;
	struct sim *m;
	unsigned type;
	unsigned order;
	unsigned first;
	unsigned second;
	uint64_t found;
	uint64_t expected;
	uint64_t desired;
	uint64_t mask;
	int matches;

	m = &the_sim;
	for (type = 0;
	     type < 4;
	     type++) {
		mask = Q(0xffffffffU, 0xffffffffU);
		if (sizes[type] != 8)
			mask = ((uint64_t)1 << (8 * sizes[type])) - 1;

		for (order = 0;
		     order < 3;
		     order++) {
			sprintf(text, "func $f global (i64 v1, i64 v2, %s v3) -> i32 {\nb0:\n  v4 = cmpxchg.%s [v1], [v2], v3 %s relaxed\n  ret v4\n}\n", types[type], types[type], used_orders[order]);
			sprintf(name, "cmpxchg %s %s", types[type], used_orders[order]);
			if (!sim_prepare(&fx, text)) {
				fixture_free(&fx);
				continue;
			}

			for (first = 0;
			     first < SIM_ATOMIC_COUNT;
			     first++) {
				for (second = 0;
				     second < SIM_ATOMIC_COUNT;
				     second++) {
					found = sim_atomic_values[first] & mask;
					expected = sim_atomic_values[second] & mask;
					desired = sim_atomic_values[(second + 3) % SIM_ATOMIC_COUNT] & mask;
					matches = found == expected;
					sim_start(m, &fx, 0);
					sim_write(m, SIM_ATOMIC_OBJECT, sizes[type], found);
					sim_write(m, SIM_ATOMIC_EXPECTED, sizes[type], expected);
					sim_set_doubleword(m, 0, SIM_ATOMIC_OBJECT);
					sim_set_doubleword(m, 1, SIM_ATOMIC_EXPECTED);
					sim_set_doubleword(m, 2, desired);
					if (sim_run(m, name) != 0)
						continue;

					/* On a match the object takes the new value; on a mismatch it keeps its own and the expected place takes it. */
					sim_check(name, "the result", m->regs[PPC_R3], matches ? 1 : 0);
					if (matches) {
						sim_check(name, "the object", sim_read(m, SIM_ATOMIC_OBJECT, sizes[type]), desired);
						sim_check(name, "the expected place", sim_read(m, SIM_ATOMIC_EXPECTED, sizes[type]), expected);
					} else {
						sim_check(name, "the object", sim_read(m, SIM_ATOMIC_OBJECT, sizes[type]), found);
						sim_check(name, "the expected place", sim_read(m, SIM_ATOMIC_EXPECTED, sizes[type]), found);
					}
				}
			}

			fixture_free(&fx);
		}
	}
}

/* Checks the loads and the stores of a byte, a halfword, a word and a doubleword: what is stored is what is loaded, and no neighbour changes. */
static void
test_sem_atomic_access(void)
{
	static const char *const type_names[4] = { "i8", "i16", "i32", "i64" };
	static const unsigned type_bytes[4] = { 1, 2, 4, 8 };
	static const char *const store_orders[3] = { "relaxed", "release", "seq_cst" };
	static const char *const load_orders[3] = { "relaxed", "acquire", "seq_cst" };
	char text[512];
	char name[64];
	struct fixture fx;
	struct sim *m;
	unsigned type;
	unsigned order;
	unsigned offset;
	unsigned value_number;
	unsigned number;
	uint64_t value;
	uint64_t expected;
	uint64_t part;

	m = &the_sim;
	for (type = 0;
	     type < 4;
	     type++) {
		for (order = 0;
		     order < 3;
		     order++) {
			sprintf(text, "func $f global (i64 v1, %s v2) -> %s {\nb0:\n  atomic.store.%s [v1], v2 %s\n  v3 = atomic.load.%s [v1] %s\n  ret v3\n}\n", type_names[type], type_names[type], type_names[type], store_orders[order], type_names[type], load_orders[order]);
			sprintf(name, "access %s %s", type_names[type], store_orders[order]);
			if (!sim_prepare(&fx, text)) {
				fixture_free(&fx);
				continue;
			}

			for (offset = 0;
			     offset < 8;
			     offset += type_bytes[type]) {
				for (value_number = 0;
				     value_number < SIM_ATOMIC_COUNT;
				     value_number++) {
					value = sim_atomic_values[value_number];
					sim_start(m, &fx, 0);
					for (number = 0;
					     number < 16;
					     number++)
						sim_write(m, SIM_ATOMIC_OBJECT + number, 1, 0x30U + number);

					sim_set_doubleword(m, 0, SIM_ATOMIC_OBJECT + offset);
					sim_set_doubleword(m, 1, value);
					if (sim_run(m, name) != 0)
						continue;

					/* The load gives back the stored bytes, extended as the calling convention says of the type's result. */
					expected = value;
					if (type == 0)
						expected = (uint64_t)sim_sext(value, 8);
					else if (type == 1)
						expected = (uint64_t)sim_sext(value, 16);
					else if (type == 2)
						expected = (uint64_t)sim_sext(value, 32);

					sim_check(name, "the loaded value", m->regs[PPC_R3], expected);

					/* The bytes of the object are the low bytes of the value, high byte first; every other byte is as it was. */
					for (number = 0;
					     number < 16;
					     number++) {
						part = 0x30U + number;
						if (number >= offset && number < offset + type_bytes[type])
							part = (value >> (8 * (offset + type_bytes[type] - 1 - number))) & 0xffU;

						sim_check(name, "a byte of the object", sim_read(m, SIM_ATOMIC_OBJECT + number, 1), part);
					}
				}
			}

			fixture_free(&fx);
		}
	}
}

/*
 * Checks the updates and the compare-and-exchange of a byte and of a halfword at every place in a doubleword: the
 * neighbours are not changed, a halfword add wraps at its width, and a failing exchange leaves the value found in a
 * place of its own width with the bytes around it as they were.
 */
static void
test_sem_atomic_subword(void)
{
	static const char *const types[2] = { "i8", "i16" };
	static const unsigned sizes[2] = { 1, 2 };
	static const char *const operation_names[6] = { "xchg", "add", "sub", "and", "or", "xor" };
	char text[512];
	char name[64];
	struct fixture fx;
	struct sim *m;
	unsigned type;
	unsigned operation;
	unsigned offset;
	unsigned first;
	unsigned number;
	uint64_t mask;
	uint64_t old_value;
	uint64_t operand;
	uint64_t part;
	uint64_t new_value;

	m = &the_sim;
	for (type = 0;
	     type < 2;
	     type++) {
		mask = ((uint64_t)1 << (8 * sizes[type])) - 1;
		for (operation = 0;
		     operation < 6;
		     operation++) {
			sprintf(text, "func $f global (i64 v1, %s v2) -> %s {\nb0:\n  v3 = atomic.rmw.%s.%s [v1], v2 seq_cst\n  ret v3\n}\n", types[type], types[type], operation_names[operation], types[type]);
			sprintf(name, "subword %s %s", operation_names[operation], types[type]);
			if (!sim_prepare(&fx, text)) {
				fixture_free(&fx);
				continue;
			}

			for (offset = 0;
			     offset < 8;
			     offset += sizes[type]) {
				for (first = 0;
				     first < SIM_ATOMIC_COUNT;
				     first++) {
					old_value = sim_atomic_values[first] & mask;
					operand = sim_atomic_values[(first + 5) % SIM_ATOMIC_COUNT];
					sim_start(m, &fx, 0);
					for (number = 0;
					     number < 16;
					     number++)
						sim_write(m, SIM_ATOMIC_OBJECT + number, 1, 0x30U + number);

					sim_write(m, SIM_ATOMIC_OBJECT + offset, sizes[type], old_value);
					sim_set_doubleword(m, 0, SIM_ATOMIC_OBJECT + offset);
					sim_set_doubleword(m, 1, operand);
					if (sim_run(m, name) != 0)
						continue;

					/* The old value comes back, the object is the new value, and each other byte is as it was. */
					new_value = sim_atomic_apply(operation, old_value, operand, sizes[type]);
					sim_check(name, "the old value", m->regs[PPC_R3], sim_atomic_result(old_value, sizes[type]));
					for (number = 0;
					     number < 16;
					     number++) {
						part = 0x30U + number;
						if (number >= offset && number < offset + sizes[type])
							part = (new_value >> (8 * (offset + sizes[type] - 1 - number))) & 0xffU;

						sim_check(name, "a byte of the object", sim_read(m, SIM_ATOMIC_OBJECT + number, 1), part);
					}
				}
			}

			fixture_free(&fx);
		}

		/* The halfword's wrap and the byte's: the largest value plus one is zero, and the next byte does not take the carry. */
		sprintf(text, "func $f global (i64 v1) -> %s {\nb0:\n  v2 = atomic.rmw.add.%s [v1], 1 seq_cst\n  ret v2\n}\n", types[type], types[type]);
		sprintf(name, "wrap %s", types[type]);
		if (sim_prepare(&fx, text)) {
			sim_start(m, &fx, 0);
			sim_write(m, SIM_ATOMIC_OBJECT, 4, Q(0, 0x11223344U));
			sim_write(m, SIM_ATOMIC_OBJECT, sizes[type], mask);
			sim_set_doubleword(m, 0, SIM_ATOMIC_OBJECT);
			if (sim_run(m, name) == 0) {
				sim_check(name, "the object", sim_read(m, SIM_ATOMIC_OBJECT, sizes[type]), 0);
				sim_check(name, "the next byte", sim_read(m, SIM_ATOMIC_OBJECT + sizes[type], 1), type == 0 ? 0x22U : 0x33U);
			}
		}

		fixture_free(&fx);

		/* A failing exchange: the expected place takes the value found at its width, and its neighbours stay. */
		sprintf(text, "func $f global (i64 v1, i64 v2, %s v3) -> i32 {\nb0:\n  v4 = cmpxchg.%s [v1], [v2], v3 seq_cst relaxed\n  ret v4\n}\n", types[type], types[type]);
		sprintf(name, "failing exchange %s", types[type]);
		if (!sim_prepare(&fx, text)) {
			fixture_free(&fx);
			continue;
		}

		for (offset = 0;
		     offset < 8;
		     offset += sizes[type]) {
			for (first = 0;
			     first < SIM_ATOMIC_COUNT;
			     first++) {
				old_value = sim_atomic_values[first] & mask;
				sim_start(m, &fx, 0);
				for (number = 0;
				     number < 16;
				     number++) {
					sim_write(m, SIM_ATOMIC_OBJECT + number, 1, 0x30U + number);
					sim_write(m, SIM_ATOMIC_EXPECTED + number, 1, 0x50U + number);
				}

				sim_write(m, SIM_ATOMIC_OBJECT + offset, sizes[type], old_value);
				sim_write(m, SIM_ATOMIC_EXPECTED + offset, sizes[type], old_value ^ 1U);
				sim_set_doubleword(m, 0, SIM_ATOMIC_OBJECT + offset);
				sim_set_doubleword(m, 1, SIM_ATOMIC_EXPECTED + offset);
				sim_set_doubleword(m, 2, 0x77U);
				if (sim_run(m, name) != 0)
					continue;

				/* No exchange: the result is 0, the object is unchanged, and the expected place holds the value found. */
				sim_check(name, "the result", m->regs[PPC_R3], 0);
				for (number = 0;
				     number < 16;
				     number++) {
					part = 0x30U + number;
					if (number >= offset && number < offset + sizes[type])
						part = (old_value >> (8 * (offset + sizes[type] - 1 - number))) & 0xffU;

					sim_check(name, "a byte of the object", sim_read(m, SIM_ATOMIC_OBJECT + number, 1), part);
					part = 0x50U + number;
					if (number >= offset && number < offset + sizes[type])
						part = (old_value >> (8 * (offset + sizes[type] - 1 - number))) & 0xffU;

					sim_check(name, "a byte of the expected place", sim_read(m, SIM_ATOMIC_EXPECTED + number, 1), part);
				}
			}
		}

		fixture_free(&fx);
	}
}

/*
 * Checks programs made of atomics: "a += 3" and its old value, "a ^= 5", a fence between two updates, and the
 * increment as a compare-and-exchange loop of every size, which also runs when another thread changes
 * the object under it.
 */
static void
test_sem_atomic_programs(void)
{
	static const char *const increment_text =
		"func $f global (i64 v1) -> %s {\n"
		"  slot s0 size %u align %u taken\n"
		"b0:\n"
		"  v2 = slotaddr s0\n"
		"  v3 = atomic.load.%s [v1] relaxed\n"
		"  store.%s [v2+0], v3 align %u\n"
		"  br b1\n"
		"b1:\n"
		"  v4 = load.%s [v2+0] align %u\n"
		"  v5 = add.%s v4, 1\n"
		"  v6 = cmpxchg.%s [v1], [v2], v5 seq_cst relaxed\n"
		"  cbr v6, b2, b1\n"
		"b2:\n"
		"  ret v4\n"
		"}\n";
	static const char *const plus_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = atomic.rmw.add.i32 [v1], 3 seq_cst",
		"  fence acq_rel",
		"  v3 = atomic.rmw.xor.i32 [v1], 5 acq_rel",
		"  v4 = atomic.load.i32 [v1] seq_cst",
		"  v5 = add.i32 v2, v3",
		"  v6 = add.i32 v5, v4",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const types[4] = { "i8", "i16", "i32", "i64" };
	static const unsigned sizes[4] = { 1, 2, 4, 8 };
	char text[1024];
	struct fixture fx;
	struct sim *m;
	unsigned number;
	unsigned interfere;
	unsigned type;
	uint64_t start;
	uint64_t second;
	uint64_t third;
	uint64_t mask;

	m = &the_sim;

	/* "a += 3; fence; a ^= 5; load": the results are the two old values and the last load. */
	if (sim_prepare_lines(&fx, plus_ir)) {
		for (number = 0;
		     number < SIM_ATOMIC_COUNT;
		     number++) {
			start = sim_atomic_values[number] & 0xffffffffU;
			sim_start(m, &fx, 0);
			sim_write(m, SIM_ATOMIC_OBJECT, 4, start);
			sim_set_doubleword(m, 0, SIM_ATOMIC_OBJECT);
			if (sim_run(m, "plus") != 0)
				continue;

			second = (start + 3U) & 0xffffffffU;
			third = second ^ 5U;
			sim_check("plus", "the object", sim_read(m, SIM_ATOMIC_OBJECT, 4), third);
			sim_check("plus", "the sum", m->regs[PPC_R3], (uint64_t)sim_sext((start + second + third) & 0xffffffffU, 32));
		}
	}

	fixture_free(&fx);

	/* The increment loop: one pass, and two when another thread adds 100 under the first compare. */
	for (type = 0;
	     type < 4;
	     type++) {
		sprintf(text, increment_text, types[type], sizes[type], sizes[type], types[type], types[type], sizes[type], types[type], sizes[type], types[type], types[type]);
		mask = Q(0xffffffffU, 0xffffffffU);
		if (sizes[type] != 8)
			mask = ((uint64_t)1 << (8 * sizes[type])) - 1;

		if (!sim_prepare(&fx, text)) {
			fixture_free(&fx);
			continue;
		}

		for (interfere = 0;
		     interfere < 2;
		     interfere++) {
			for (number = 0;
			     number < SIM_ATOMIC_COUNT;
			     number++) {
				start = sim_atomic_values[number] & mask;
				sim_start(m, &fx, 0);
				sim_write(m, SIM_ATOMIC_OBJECT, sizes[type], start);
				sim_set_doubleword(m, 0, SIM_ATOMIC_OBJECT);
				m->interfere = (int)interfere;
				if (sim_run(m, "increment") != 0)
					continue;

				/* The result is the value the successful pass saw, and the object is one more. */
				second = start;
				if (interfere)
					second = (start + 100U) & mask;

				sim_check("increment", "the value seen", m->regs[PPC_R3], sim_atomic_result(second, sizes[type]));
				sim_check("increment", "the object", sim_read(m, SIM_ATOMIC_OBJECT, sizes[type]), (second + 1U) & mask);
			}
		}

		fixture_free(&fx);
	}
}

int
main(void)
{
	/* The expected texts. */
	test_params_in_registers();
	test_params_in_the_save_area();
	test_float_params_run_out();
	test_aggregate_params();
	test_float_aggregate_params();
	test_large_aggregate_param();
	test_hidden_result_pointer();
	test_aggregate_returns();
	test_direct_call();
	test_argument_extension();
	test_indirect_call();
	test_call_ten_arguments();
	test_float_register_arguments();
	test_float_argument_modes();
	test_aggregate_calls();
	test_complex_params();
	test_call_with_complex_in_the_save_area();
	test_aggregate_argument_bytes();
	test_variadic_with_many_named();
	test_small_aggregate_in_the_save_area();
	test_scalar_arguments_in_the_save_area();
	test_result_widths();
	test_complex_split_between_register_and_area();
	test_large_aggregate_argument();
	test_unfolded_slot_addresses();
	test_folded_block_operations();
	test_variable_argument_kinds();
	test_huge_call();
	test_made_slots();
	test_complex_split_between_float_and_general_register();
	test_call_with_offset();
	test_conservative_forms();
	test_variable_argument_small_and_floating();
	test_symbols();
	test_p64_pic_symbol_address();
	test_p64_tls_local_exec();
	test_p64_tls_initial_exec();
	test_p64_tls_general_dynamic();
	test_p64_tls_offset();
	test_p64_tls_folded_load();
	test_p64_tls_relocations();
	test_stack_allocation();
	test_variable_arguments();
	test_float_values_and_fusion();
	test_folded_slot_addresses();

	/* The refusals and the description of the return. */
	test_refusals();
	test_p64_atomic_isel();
	test_return_masks();

	/* Caller and callee against the layout. */
	test_generated_signatures();

	/* Calls, the TOC and aggregates run on a simulated machine. */
	test_sem_direct_integers();
	test_sem_narrow_arguments();
	test_sem_float_arguments();
	test_sem_prototype_modes();
	test_sem_aggregates();
	test_sem_aggregate_results();
	test_sem_toc_references();
	test_sem_tls();
	test_sem_indirect_calls();
	test_sem_variable_arguments();
	test_sem_long_lists();
	test_sem_random_signatures();
	test_sem_atomic_update();
	test_sem_atomic_cmpxchg();
	test_sem_atomic_access();
	test_sem_atomic_subword();
	test_sem_atomic_programs();
	printf("test_p64_isel: simulated machine cases: direct %lu, indirect %lu, float %lu, aggregate %lu, ", sim_counts[SIM_COUNT_DIRECT], sim_counts[SIM_COUNT_INDIRECT], sim_counts[SIM_COUNT_FLOAT], sim_counts[SIM_COUNT_AGGREGATE]);
	printf("return %lu, toc %lu, variadic %lu, long %lu, random %lu\n", sim_counts[SIM_COUNT_RETURN], sim_counts[SIM_COUNT_TOC], sim_counts[SIM_COUNT_VARIADIC], sim_counts[SIM_COUNT_LONG], sim_counts[SIM_COUNT_RANDOM]);

	return check_report("test_p64_isel");
}
