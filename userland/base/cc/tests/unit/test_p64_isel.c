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
 * every mask of registers (r3, r4 and f1 to f8) is checked.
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
		if (operand->u.mem.slot >= 0)
			zc_buf_printf(out, "s%ld", (long)operand->u.mem.slot);
		else
			print_register(out, operand->u.mem.base);

		zc_buf_printf(out, "%+ld", (long)operand->u.mem.disp);
		zc_buf_printf(out, "].%u", operand->size);
		break;

	case CG_OPD_SYM:
		print_symbol(out, module, operand->u.sym.symbol, operand->u.sym.addend);
		zc_buf_puts(out, operand->u.sym.ref == CG_REF_CALL ? " call" : (operand->u.sym.ref == CG_REF_GOT ? " got" : " toc"));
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

/* Checks forms the lowering keeps on a plain footing: an 8-byte aggregate of alignment 1 is stored through a register (a doubleword store wants an offset known to be a multiple of 4), a slot address read in another block is not folded, and a comparison read twice is a value. */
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

/* Checks the forms the lowering refuses: atomics, thread-local objects and extended floating types are reported as errors. */
static void
test_refusals(void)
{
	static const char *const ir_atomic[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = atomic.load.i32 [v1] seq_cst",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const ir_tls[] = {
		"object $t size 4 align 4 global tls zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const ir_extended[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.f80 0x3fff:0x8000000000000000",
		"  ret",
		"}",
		NULL
	};
	static const char *const *const cases[3] = { ir_atomic, ir_tls, ir_extended };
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
	test_stack_allocation();
	test_variable_arguments();
	test_float_values_and_fusion();
	test_folded_slot_addresses();

	/* The refusals and the description of the return. */
	test_refusals();
	test_return_masks();

	/* Caller and callee against the layout. */
	test_generated_signatures();

	return check_report("test_p64_isel");
}
