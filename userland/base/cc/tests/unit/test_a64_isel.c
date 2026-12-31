/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of arm64 instruction selection.
 *
 * Every function is written as IR text, lowered, and its machine code is
 * printed one instruction per line as "block: OPCODE operands" and compared
 * with a text written by hand from the selection rules: operands are
 * written destination first; "vN" is virtual register N (the registers of
 * the IR function come first, in order, then the temporaries the selection
 * makes), "%name" a physical register, ".N" the width of the access in
 * bytes, "sN" a frame slot and "$name" a symbol.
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
#include "ld/ld.h"
#include "arm64/a64.h"

/* The names of the condition codes, indexed by the code. */
static const char *const condition_names[15] = {
	"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al"
};

/* Which IR operations a successfully lowered test function used; the last test reads it. */
static unsigned char covered_operations[IR_UNREACHABLE + 1];

/* The most distinct virtual registers of one class that one instruction read, over every function lowered. */
static unsigned most_uses_in_one_class;

/* One IR function under test: its module, the machine function made from it and the diagnostics. */
struct fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	struct ir_func *ir;
	int parsed;
	int lowered;
};

/* Returns the name of a machine opcode. */
static const char *
opcode_name(
	uint32_t opcode)
{
	switch (opcode) {
	case A64_MOV: return "MOV";
	case A64_MOVZ: return "MOVZ";
	case A64_MOVK: return "MOVK";
	case A64_MOVN: return "MOVN";
	case A64_ORR_IMM_ZR: return "ORR_IMM_ZR";
	case A64_ADD: return "ADD";
	case A64_SUB: return "SUB";
	case A64_AND: return "AND";
	case A64_ORR: return "ORR";
	case A64_EOR: return "EOR";
	case A64_MVN: return "MVN";
	case A64_NEG: return "NEG";
	case A64_MUL: return "MUL";
	case A64_UMULH: return "UMULH";
	case A64_SMULH: return "SMULH";
	case A64_ROR: return "ROR";
	case A64_SDIV: return "SDIV";
	case A64_UDIV: return "UDIV";
	case A64_LSL: return "LSL";
	case A64_LSR: return "LSR";
	case A64_ASR: return "ASR";
	case A64_SXTB: return "SXTB";
	case A64_SXTH: return "SXTH";
	case A64_SXTW: return "SXTW";
	case A64_UXTB: return "UXTB";
	case A64_UXTH: return "UXTH";
	case A64_UXTW: return "UXTW";
	case A64_CMP: return "CMP";
	case A64_CSET: return "CSET";
	case A64_REV16: return "REV16";
	case A64_REV: return "REV";
	case A64_ADRP: return "ADRP";
	case A64_ADD_LO12: return "ADD_LO12";
	case A64_LDR_GOT: return "LDR_GOT";
	case A64_LDR: return "LDR";
	case A64_STR: return "STR";
	case A64_LDR_FP: return "LDR_FP";
	case A64_STR_FP: return "STR_FP";
	case A64_LDP: return "LDP";
	case A64_STP: return "STP";
	case A64_B: return "B";
	case A64_BCOND: return "BCOND";
	case A64_CBZ: return "CBZ";
	case A64_CBNZ: return "CBNZ";
	case A64_TBZ: return "TBZ";
	case A64_TBNZ: return "TBNZ";
	case A64_BL: return "BL";
	case A64_RET: return "RET";
	case A64_JMP_TABLE: return "JMP_TABLE";
	case A64_JT_TARGET: return "JT_TARGET";
	case A64_SUB_SP: return "SUB_SP";
	case A64_ALLOCA_ADDR: return "ALLOCA_ADDR";
	case A64_MOV_FROM_SP: return "MOV_FROM_SP";
	case A64_MOV_TO_SP: return "MOV_TO_SP";
	case A64_FMOV: return "FMOV";
	case A64_FMOV_TO_GPR: return "FMOV_TO_GPR";
	case A64_FMOV_FROM_GPR: return "FMOV_FROM_GPR";
	case A64_FMOV_ZERO: return "FMOV_ZERO";
	case A64_FADD: return "FADD";
	case A64_FSUB: return "FSUB";
	case A64_FMUL: return "FMUL";
	case A64_FDIV: return "FDIV";
	case A64_FNEG: return "FNEG";
	case A64_FCMP: return "FCMP";
	case A64_SCVTF: return "SCVTF";
	case A64_UCVTF: return "UCVTF";
	case A64_FCVTZS: return "FCVTZS";
	case A64_FCVTZU: return "FCVTZU";
	case A64_FCVT: return "FCVT";
	case A64_LDAR: return "LDAR";
	case A64_STLR: return "STLR";
	case A64_ATOMIC_RMW_LOOP: return "ATOMIC_RMW_LOOP";
	case A64_CMPXCHG_LOOP: return "CMPXCHG_LOOP";
	case A64_DMB: return "DMB";
	case A64_MRS_TP: return "MRS_TP";
	case A64_TLS_LE: return "TLS_LE";
	case A64_TLS_IE: return "TLS_IE";
	case A64_TLS_GD: return "TLS_GD";
	case A64_ASM: return "ASM";
	case A64_TRAP: return "TRAP";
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

	/* The general registers, then the V registers, then the stack pointer and the zero register. */
	if (reg >= A64_X0 && reg <= A64_X30)
		zc_buf_printf(out, "%%x%u", (unsigned)(reg - A64_X0));
	else if (reg >= A64_V0 && reg <= A64_V31)
		zc_buf_printf(out, "%%v%u", (unsigned)(reg - A64_V0));
	else if (reg == A64_SP)
		zc_buf_puts(out, "%sp");
	else if (reg == A64_XZR)
		zc_buf_puts(out, "%xzr");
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
	const char *reference;
	unsigned long packed;

	operand = &inst->op[position];

	/* The condition of a branch or a set, the mask of a return and the packed registers of a call are not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == A64_BCOND && position == 0) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == A64_CSET && position == 1) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == A64_RET) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == A64_BL) {
		packed = (unsigned long)operand->u.imm;
		zc_buf_printf(out, "{gpr=%lu fpr=%lu x8=%lu stack=%lu}", packed & 255UL, (packed >> 8) & 255UL, (packed >> 16) & 1UL, packed >> 20);
		return;
	}

	if (operand->kind == CG_OPD_IMM && position == 3 && inst->operand_count == 4 &&
	    (inst->opcode == A64_ADD || inst->opcode == A64_SUB || inst->opcode == A64_AND || inst->opcode == A64_ORR || inst->opcode == A64_EOR)) {
		if (operand->size == CG_MEM_EXT_SXTW) {
			if (operand->u.imm != 0)
				zc_buf_printf(out, "sxtw #%ld", (long)operand->u.imm);
			else
				zc_buf_puts(out, "sxtw");
		} else if (operand->size == CG_MEM_EXT_UXTW) {
			if (operand->u.imm != 0)
				zc_buf_printf(out, "uxtw #%ld", (long)operand->u.imm);
			else
				zc_buf_puts(out, "uxtw");
		} else {
			zc_buf_printf(out, "lsl #%ld", (long)operand->u.imm);
		}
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
		if (operand->u.mem.slot >= 0) {
			zc_buf_printf(out, "s%ld", (long)operand->u.mem.slot);
		} else if (operand->u.mem.symbol != 0) {
			print_symbol(out, module, operand->u.mem.symbol, 0);
		} else {
			print_register(out, operand->u.mem.base);
		}

		if (operand->u.mem.index != CG_REG_NONE) {
			zc_buf_putc(out, ',');
			print_register(out, operand->u.mem.index);
			if (operand->u.mem.extend == CG_MEM_EXT_SXTW)
				zc_buf_puts(out, ",sxtw");
			else if (operand->u.mem.extend == CG_MEM_EXT_UXTW)
				zc_buf_puts(out, ",uxtw");
			if (operand->u.mem.scale > 1)
				zc_buf_printf(out, "*%u", operand->u.mem.scale);
		}

		zc_buf_printf(out, "%+ld", (long)operand->u.mem.disp);
		zc_buf_printf(out, "].%u", operand->size);
		break;

	case CG_OPD_SYM:
		print_symbol(out, module, operand->u.sym.symbol, operand->u.sym.addend);
		reference = "pcrel";
		if (operand->u.sym.ref == CG_REF_CALL)
			reference = "call";
		else if (operand->u.sym.ref == CG_REF_GOT)
			reference = "got";

		zc_buf_printf(out, " %s", reference);
		break;

	case CG_OPD_BLOCK:
		zc_buf_printf(out, "b%u", (unsigned)operand->u.block);
		break;

	default:
		zc_buf_puts(out, "?");
		break;
	}
}

/* Writes the whole machine function, one instruction a line. */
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
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (position == 0)
					zc_buf_putc(out, ' ');
				else
					zc_buf_puts(out, ", ");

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

/* Parses IR text given as one text into a fresh module of the arm64 target. */
static void
fixture_parse_text(
	struct fixture *fx,
	const char *text,
	size_t length)
{
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_a64_isel", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_arm64, &fx->diag);

	/* Reads the text. */
	status = ir_parse(text, length, "case.ir", &fx->module);
	CHECK_I64(status, 0);
	if (status == 0)
		fx->parsed = 1;
}

/* Parses IR text into a fresh module of the arm64 target; the lines end with NULL. */
static void
fixture_parse(
	struct fixture *fx,
	const char *const *lines)
{
	struct zc_buf text;

	/* Joins the lines and reads them. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	fixture_parse_text(fx, (const char *)text.data, text.length);
	zc_buf_free(&text);
}

/* Finds the IR function of the given name. */
static struct ir_func *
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
	memset(&info, 0, sizeof(info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info.tied[position] = -1;

	a64_operand_info(inst, &info);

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
	struct ir_block *block;
	const struct cg_block *machine_block;
	uint32_t block_number;
	uint32_t inst_number;
	int status;

	/* Lowers it as the code generator would. */
	fx->ir = fixture_function(fx, name);
	if (fx->ir == NULL)
		return;

	cg_func_init(&fx->func, &fx->arena, name);
	status = a64_lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, &a64_cg_target_ops);
	status = cg_verify(&fx->func, &a64_cg_target_ops, 0, &fx->diag);
	CHECK_I64(status, 0);

	/* Remembers which operations were lowered. */
	for (block_number = 0;
	     block_number < ir_block_count(fx->ir);
	     block_number++) {
		block = ir_block_at(fx->ir, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++)
			covered_operations[ir_inst_at(block, inst_number)->op] = 1;
	}

	/* Counts what each machine instruction reads. */
	for (block_number = 0;
	     block_number < cg_block_count(&fx->func);
	     block_number++) {
		machine_block = cg_block_at(&fx->func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(machine_block);
		     inst_number++)
			note_register_reads(&fx->func, cg_inst_at(machine_block, inst_number));
	}
}

/* Frees what a fixture holds. */
static void
fixture_close(
	struct fixture *fx)
{
	/* The machine function first, since its arena holds the maps. */
	if (fx->lowered)
		cg_func_free(&fx->func);

	zc_arena_free(&fx->arena);
	ir_module_free(&fx->module);
}

/* Lowers a function and compares its machine code with the expected lines. */
static void
expect_function(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	/* Lowers the function. */
	fixture_parse(&fx, ir_lines);
	if (fx.parsed)
		fixture_lower(&fx, function);

	/* Compares the printed machine code with the hand-written text. */
	if (fx.lowered) {
		zc_buf_init(&actual);
		zc_buf_init(&expected);
		print_function(&actual, &fx.module, &fx.func);
		join_lines(&expected, expected_lines);
		zc_buf_putc(&expected, 0);
		compare_text(name, (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);
	}

	fixture_close(&fx);
}

/* Checks the shape of a frame slot of the machine function: its size and alignment. */
static void
check_slot(
	const struct cg_func *func,
	uint32_t index,
	uint64_t size,
	unsigned align)
{
	/* The slot must exist. */
	CHECK(index < cg_slot_count(func));
	if (index >= cg_slot_count(func))
		return;

	CHECK_U64(cg_slot_at(func, index)->size, size);
	CHECK_U64(cg_slot_at(func, index)->align, align);
}

/* Checks lower add imm and reg: a sum takes an immediate that an add holds, shifted or not, and any other constant goes through a register. */
static void
test_a64_lower_add_imm_and_reg(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2, i64 v3) -> i64 {",
		"b0:",
		"  v4 = add.i32 v1, v2",
		"  v5 = add.i32 v4, 100",
		"  v6 = add.i32 v5, 4096",
		"  v7 = add.i64 v3, 0xfff000",
		"  v8 = add.i64 v7, 4097",
		"  v9 = add.i64 3, v3",
		"  ret v8",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.8, %x2.8",
		"0: B b1",
		"1: ADD v3.4, v0.4, v1.4",
		"1: ADD v4.4, v3.4, $100",
		"1: ADD v5.4, v4.4, $4096",
		"1: ADD v6.8, v2.8, $16773120",
		"1: MOVZ v9.8, $4097, $0",
		"1: ADD v7.8, v6.8, v9.8",
		"1: ADD v8.8, v2.8, $3",
		"1: MOV %x0.8, v7.8",
		"1: RET mask=1",
		NULL
	};

	/* 100, 4096 (1 shifted by 12) and 0xfff000 are the constants an add holds; 4097 is neither, so it is made in a register; a constant on the left of a sum swaps sides. */
	expect_function("add", ir, "f", expected);
}

/* Checks lower sub negative imm: a negative constant turns an add into a subtract and back, and a constant too big for either goes through a register. */
static void
test_a64_lower_sub_negative_imm(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2) -> i64 {",
		"b0:",
		"  v3 = add.i64 v1, -16",
		"  v4 = sub.i64 v3, -4096",
		"  v5 = sub.i32 v2, 1",
		"  v6 = add.i32 v2, 0xffffffff",
		"  v7 = sub.i64 v4, 0x1000000",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: SUB v2.8, v0.8, $16",
		"1: ADD v3.8, v2.8, $4096",
		"1: SUB v4.4, v1.4, $1",
		"1: SUB v5.4, v1.4, $1",
		"1: MOVZ v7.8, $256, $16",
		"1: SUB v6.8, v3.8, v7.8",
		"1: MOV %x0.8, v2.8",
		"1: RET mask=1",
		NULL
	};

	/* Adding -16 subtracts 16, subtracting -4096 adds 4096, and 0xffffffff in 32 bits is -1; 0x1000000 is one past the shifted range. */
	expect_function("sub", ir, "f", expected);
}

/* Checks lower logical imm: a bitwise operation takes a constant that is a rotated run of ones, and anything else goes through a register. */
static void
test_a64_lower_logical_imm(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2) -> i64 {",
		"b0:",
		"  v3 = and.i64 v1, 255",
		"  v4 = or.i32 v2, 0x80000000",
		"  v5 = xor.i64 v1, 0",
		"  v6 = and.i64 v1, -1",
		"  v7 = and.i32 v2, 0x12345",
		"  v8 = or.i64 0x00ff00ff00ff00ff, v1",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: AND v2.8, v0.8, $255",
		"1: ORR v3.4, v1.4, $2147483648",
		"1: MOVZ v8.8, $0, $0",
		"1: EOR v4.8, v0.8, v8.8",
		"1: MOVN v9.8, $0, $0",
		"1: AND v5.8, v0.8, v9.8",
		"1: MOVZ v10.4, $9029, $0",
		"1: MOVK v10.4, $1, $16",
		"1: AND v6.4, v1.4, v10.4",
		"1: ORR v7.8, v0.8, $71777214294589695",
		"1: MOV %x0.8, v2.8",
		"1: RET mask=1",
		NULL
	};

	/* 0xff, the single bit 0x80000000 and 0x00ff00ff00ff00ff are patterns of ones; zero, all ones and 0x12345 are not. */
	expect_function("logical", ir, "f", expected);
}

/* Checks move constant rules: the four rules in order, for 64 and 32 bits. */
static void
test_a64_move_constant_rules(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.i64 0",
		"  v2 = const.i64 0x1234",
		"  v3 = const.i64 0xFFFFFFFFFFFF1234",
		"  v4 = const.i64 0x00FF00FF00FF00FF",
		"  v5 = const.i64 0x123456789ABCDEF0",
		"  v6 = const.i64 -1",
		"  v7 = const.i32 -1",
		"  v8 = const.i64 0xFFFF0000FFFF1234",
		"  v9 = const.i32 0x12345678",
		"  v10 = const.i32 0xFFFF1234",
		"  v11 = const.i64 0xFFFFFFFF00000000",
		"  v12 = const.i64 0x00000000FFFF0000",
		"  v13 = const.i64 0x0001000200030004",
		"  v14 = const.i64 0xFFFFFFFF1234FFFF",
		"  v15 = const.i64 0x5678FFFF1234FFFF",
		"  v16 = const.i64 0x1234000056780000",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: MOVZ v0.8, $0, $0",
		"1: MOVZ v1.8, $4660, $0",
		"1: MOVN v2.8, $60875, $0",
		"1: ORR_IMM_ZR v3.8, $71777214294589695",
		"1: MOVZ v4.8, $57072, $0",
		"1: MOVK v4.8, $39612, $16",
		"1: MOVK v4.8, $22136, $32",
		"1: MOVK v4.8, $4660, $48",
		"1: MOVN v5.8, $0, $0",
		"1: MOVN v6.4, $0, $0",
		"1: MOVN v7.8, $60875, $0",
		"1: MOVK v7.8, $0, $32",
		"1: MOVZ v8.4, $22136, $0",
		"1: MOVK v8.4, $4660, $16",
		"1: MOVN v9.4, $60875, $0",
		"1: ORR_IMM_ZR v10.8, $-4294967296",
		"1: MOVZ v11.8, $65535, $16",
		"1: MOVZ v12.8, $4, $0",
		"1: MOVK v12.8, $3, $16",
		"1: MOVK v12.8, $2, $32",
		"1: MOVK v12.8, $1, $48",
		"1: MOVN v13.8, $60875, $16",
		"1: MOVN v14.8, $60875, $16",
		"1: MOVK v14.8, $22136, $48",
		"1: MOVZ v15.8, $22136, $16",
		"1: MOVK v15.8, $4660, $48",
		"1: RET mask=0",
		NULL
	};

	/* Rule 1: one nonzero 16-bit chunk is a MOVZ; rule 2: one chunk that is not all ones is a MOVN; rule 3: a run pattern is an ORR; rule 4: MOVN with MOVK when ones outnumber zeros, else MOVZ with MOVK. */
	expect_function("constants", ir, "f", expected);
}

/* Checks lower mul div rem: a remainder is a divide, a multiply and a subtract, and a constant operand of a product is made in a register. */
static void
test_a64_lower_mul_div_rem(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2, i64 v3, i64 v4) -> i64 {",
		"b0:",
		"  v5 = mul.i32 v1, v2",
		"  v6 = sdiv.i32 v1, v2",
		"  v7 = udiv.i64 v3, v4",
		"  v8 = srem.i32 v1, v2",
		"  v9 = urem.i64 v3, v4",
		"  v10 = mul.i32 v1, 7",
		"  ret v9",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.8, %x2.8",
		"0: MOV v3.8, %x3.8",
		"0: B b1",
		"1: MUL v4.4, v0.4, v1.4",
		"1: SDIV v5.4, v0.4, v1.4",
		"1: UDIV v6.8, v2.8, v3.8",
		"1: SDIV v10.4, v0.4, v1.4",
		"1: MUL v11.4, v10.4, v1.4",
		"1: SUB v7.4, v0.4, v11.4",
		"1: UDIV v12.8, v2.8, v3.8",
		"1: MUL v13.8, v12.8, v3.8",
		"1: SUB v8.8, v2.8, v13.8",
		"1: MOVZ v14.4, $7, $0",
		"1: MUL v9.4, v0.4, v14.4",
		"1: MOV %x0.8, v8.8",
		"1: RET mask=1",
		NULL
	};

	/* A remainder is the dividend less the quotient times the divisor, since the fused form would read three registers. */
	expect_function("mul div rem", ir, "f", expected);
}

/* Checks lower div i8 extends: an 8-bit operand is extended to 32 bits by the signedness of the divide before it. */
static void
test_a64_lower_div_i8_extends(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i8 v2) -> i8 {",
		"b0:",
		"  v3 = sdiv.i8 v1, v2",
		"  v4 = udiv.i8 v1, v2",
		"  v5 = srem.i8 v1, 7",
		"  v6 = udiv.i8 v1, 200",
		"  v7 = sdiv.i8 v1, -3",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: SXTB v7.4, v0.4",
		"1: SXTB v8.4, v1.4",
		"1: SDIV v2.4, v7.4, v8.4",
		"1: UXTB v9.4, v0.4",
		"1: UXTB v10.4, v1.4",
		"1: UDIV v3.4, v9.4, v10.4",
		"1: SXTB v11.4, v0.4",
		"1: MOVZ v12.4, $7, $0",
		"1: SDIV v13.4, v11.4, v12.4",
		"1: MUL v14.4, v13.4, v12.4",
		"1: SUB v4.4, v11.4, v14.4",
		"1: UXTB v15.4, v0.4",
		"1: MOVZ v16.4, $200, $0",
		"1: UDIV v5.4, v15.4, v16.4",
		"1: SXTB v17.4, v0.4",
		"1: MOVN v18.4, $2, $0",
		"1: SDIV v6.4, v17.4, v18.4",
		"1: MOV %x0.4, v2.4",
		"1: RET mask=1",
		NULL
	};

	/* A constant divisor is made already extended: 200 by zero (an unsigned divide), -3 by sign to 0xfffffffd (a signed one). */
	expect_function("div i8", ir, "f", expected);
}

/* Checks lower shift i8 extends: a left shift needs no extension, a right shift extends first, and the amount is masked to the width. */
static void
test_a64_lower_shift_i8_extends(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i8 v2, i64 v3, i32 v4) -> i64 {",
		"b0:",
		"  v5 = shl.i8 v1, 3",
		"  v6 = lshr.i8 v1, 3",
		"  v7 = ashr.i8 v1, v2",
		"  v8 = shl.i64 v3, 63",
		"  v9 = lshr.i32 v4, 33",
		"  v10 = shl.i64 v3, v3",
		"  ret v8",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.8, %x2.8",
		"0: MOV v3.4, %x3.4",
		"0: B b1",
		"1: LSL v4.4, v0.4, $3",
		"1: UXTB v10.4, v0.4",
		"1: LSR v5.4, v10.4, $3",
		"1: SXTB v11.4, v0.4",
		"1: ASR v6.4, v11.4, v1.4",
		"1: LSL v7.8, v2.8, $63",
		"1: LSR v8.4, v3.4, $1",
		"1: LSL v9.8, v2.8, v2.8",
		"1: MOV %x0.8, v7.8",
		"1: RET mask=1",
		NULL
	};

	/* 33 in a 32-bit shift is 1; the right shifts of an 8-bit value bring defined bits down only after an extension. */
	expect_function("shift i8", ir, "f", expected);
}

/* Checks lower icmp value: a comparison is a cmp and a cset, with a constant as an immediate of either sign or from a register. */
static void
test_a64_lower_icmp_value(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i32 v3) -> i32 {",
		"b0:",
		"  v4 = icmp.eq.i64 v1, v2",
		"  v5 = icmp.slt.i64 v1, 100",
		"  v6 = icmp.ult.i32 v3, 4096",
		"  v7 = icmp.sge.i32 v3, -5",
		"  v8 = icmp.ugt.i64 v1, -1",
		"  v9 = icmp.ne.i64 v1, 0x123456",
		"  ret v9",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: MOV v2.4, %x2.4",
		"0: B b1",
		"1: CMP v0.8, v1.8",
		"1: CSET v3.4, eq",
		"1: CMP v0.8, $100",
		"1: CSET v4.4, lt",
		"1: CMP v2.4, $4096",
		"1: CSET v5.4, lo",
		"1: CMP v2.4, $-5",
		"1: CSET v6.4, ge",
		"1: CMP v0.8, $-1",
		"1: CSET v7.4, hi",
		"1: MOVZ v9.8, $13398, $0",
		"1: MOVK v9.8, $18, $16",
		"1: CMP v0.8, v9.8",
		"1: CSET v8.4, ne",
		"1: MOV %x0.4, v8.4",
		"1: RET mask=1",
		NULL
	};

	/* The condition codes are eq, lt, lo (unsigned lower), ge, hi (unsigned higher) and ne; a negative constant is a compare-negative the instruction carries as a negative immediate. */
	expect_function("icmp value", ir, "f", expected);
}

/* Checks lower icmp fused branch: a comparison read only by the branch after it is a cmp and a conditional branch; any other use makes the value. */
static void
test_a64_lower_icmp_fused_branch(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  v4 = icmp.eq.i32 v1, v2",
		"  v5 = copy.i32 v4",
		"  cbr v5, b1, b3",
		"b3:",
		"  v6 = icmp.ne.i32 v1, v2",
		"  cbr v6, b1, b4",
		"b4:",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: CMP v0.4, v1.4",
		"1: BCOND lt, b2",
		"1: B b3",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: CMP v0.4, v1.4",
		"3: CSET v3.4, eq",
		"3: MOV v4.4, v3.4",
		"3: CBNZ v4.4, b2",
		"3: B b4",
		"4: CMP v0.4, v1.4",
		"4: CSET v5.4, ne",
		"4: CBNZ v5.4, b2",
		"4: B b5",
		"5: MOV %x0.4, v5.4",
		"5: RET mask=1",
		NULL
	};

	static const char *const other_ir[] = {
		"func $g global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.eq.i32 v1, v2",
		"  cbr v2, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 0",
		"}",
		"func $h global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.eq.i32 v1, v2",
		"  cbr 1, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const other_g_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: CMP v0.4, v1.4",
		"1: CSET v2.4, eq",
		"1: CBNZ v1.4, b2",
		"1: B b3",
		"2: MOV %x0.4, v2.4",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $0, $0",
		"3: RET mask=1",
		NULL
	};
	static const char *const other_h_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: CMP v0.4, v1.4",
		"1: CSET v2.4, eq",
		"1: B b2",
		"2: MOV %x0.4, v2.4",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $0, $0",
		"3: RET mask=1",
		NULL
	};

	/* Only the first comparison is fused; the second is followed by a copy, the third has a second reader in the block it branches to. */
	expect_function("fused", ir, "f", expected);

	/* A branch on some other register, or on a constant, is not the comparison's branch. */
	expect_function("another condition", other_ir, "g", other_g_expected);
	expect_function("constant condition", other_ir, "h", other_h_expected);
}

/* Checks lower icmp i16 extends: a 16-bit comparison extends by the signedness of its condition, and a constant is compared as the extension would make it. */
static void
test_a64_lower_icmp_i16_extends(void)
{
	static const char *const ir[] = {
		"func $f global (i16 v1, i16 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i16 v1, v2",
		"  v4 = icmp.ult.i16 v1, v2",
		"  v5 = icmp.eq.i16 v1, 255",
		"  v6 = icmp.slt.i16 v1, 0xffff",
		"  v7 = icmp.ugt.i16 v1, 0xfffe",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: SXTH v7.4, v0.4",
		"1: SXTH v8.4, v1.4",
		"1: CMP v7.4, v8.4",
		"1: CSET v2.4, lt",
		"1: UXTH v9.4, v0.4",
		"1: UXTH v10.4, v1.4",
		"1: CMP v9.4, v10.4",
		"1: CSET v3.4, lo",
		"1: UXTH v11.4, v0.4",
		"1: CMP v11.4, $255",
		"1: CSET v4.4, eq",
		"1: SXTH v12.4, v0.4",
		"1: CMP v12.4, $-1",
		"1: CSET v5.4, lt",
		"1: UXTH v13.4, v0.4",
		"1: MOVZ v14.4, $65534, $0",
		"1: CMP v13.4, v14.4",
		"1: CSET v6.4, hi",
		"1: MOV %x0.4, v6.4",
		"1: RET mask=1",
		NULL
	};

	/* Signed order sign-extends and the rest zero-extend; 0xffff is -1 to a signed comparison and 65535 to an unsigned one. */
	expect_function("icmp i16", ir, "f", expected);
}

/* Checks lower sext zext trunc: each extension is the instruction of the width of its source, a truncation is a copy, a constant is converted at compile time. */
static void
test_a64_lower_sext_zext_trunc(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i16 v2, i32 v3, i64 v4) -> i64 {",
		"b0:",
		"  v5 = sext.i64.i8 v1",
		"  v6 = sext.i32.i16 v2",
		"  v7 = sext.i64.i32 v3",
		"  v8 = zext.i64.i8 v1",
		"  v9 = zext.i32.i16 v2",
		"  v10 = zext.i64.i32 v3",
		"  v11 = trunc.i8.i64 v4",
		"  v12 = trunc.i32.i64 v4",
		"  v13 = sext.i64.i8 -2",
		"  v14 = zext.i64.i8 -2",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.4, %x2.4",
		"0: MOV v3.8, %x3.8",
		"0: B b1",
		"1: SXTB v4.8, v0.4",
		"1: SXTH v5.4, v1.4",
		"1: SXTW v6.8, v2.4",
		"1: UXTB v7.8, v0.4",
		"1: UXTH v8.4, v1.4",
		"1: UXTW v9.8, v2.4",
		"1: MOV v10.4, v3.4",
		"1: MOV v11.4, v3.4",
		"1: MOVN v12.8, $1, $0",
		"1: MOVZ v13.8, $254, $0",
		"1: MOV %x0.8, v4.8",
		"1: RET mask=1",
		NULL
	};

	/* The 32-to-64 zero extension is a 32-bit move, so it is a MOV that the allocator must keep. */
	expect_function("conversions", ir, "f", expected);
}

/* Checks lower load store sizes: each access has the size of its type, and a stored zero comes from the zero register. */
static void
test_a64_lower_load_store_sizes(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = load.i8 [v1+0] align 1",
		"  v3 = load.i16 [v1+2] align 2",
		"  v4 = load.i32 [v1+4] align 4",
		"  v5 = load.i64 [v1+8] align 8",
		"  store.i8 [v1+16], 7 align 1",
		"  store.i16 [v1+18], v3 align 2",
		"  store.i32 [v1+20], v4 align 4",
		"  store.i64 [v1+24], v5 align 8",
		"  store.i64 [v1+32], 0 align 8",
		"  store.i32 [v1+40], 0 align 4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v1.4, [v0+0].1",
		"1: LDR v2.4, [v0+2].2",
		"1: LDR v3.4, [v0+4].4",
		"1: LDR v4.8, [v0+8].8",
		"1: MOVZ v5.4, $7, $0",
		"1: STR v5.4, [v0+16].1",
		"1: STR v2.4, [v0+18].2",
		"1: STR v3.4, [v0+20].4",
		"1: STR v4.8, [v0+24].8",
		"1: STR %xzr.8, [v0+32].8",
		"1: STR %xzr.4, [v0+40].4",
		"1: MOV %x0.8, v4.8",
		"1: RET mask=1",
		NULL
	};

	/* The register is a w register for every width up to 32 bits and an x register for 64; the memory operand names the width. */
	expect_function("sizes", ir, "f", expected);
}

/* Checks lower large offset: a displacement the access cannot hold is added to the base first, and a folded slot address keeps its displacement for the frame layout. */
static void
test_a64_lower_large_offset(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"  slot s0 size 16 align 4 local",
		"b0:",
		"  v2 = load.i32 [v1+16380] align 4",
		"  v3 = load.i32 [v1+16384] align 4",
		"  v4 = load.i32 [v1-200] align 4",
		"  v5 = load.i32 [v1-300] align 4",
		"  v6 = load.i64 [v1+4] align 4",
		"  v7 = load.i64 [v1+300] align 8",
		"  v8 = slotaddr s0",
		"  v9 = load.i32 [v8+100000] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v1.4, [v0+16380].4",
		"1: ADD v9.8, v0.8, $16384",
		"1: LDR v2.4, [v9+0].4",
		"1: LDR v3.4, [v0-200].4",
		"1: SUB v10.8, v0.8, $300",
		"1: LDR v4.4, [v10+0].4",
		"1: LDR v5.8, [v0+4].8",
		"1: ADD v11.8, v0.8, $300",
		"1: LDR v6.8, [v11+0].8",
		"1: LDR v8.4, [s0+100000].4",
		"1: MOV %x0.4, v1.4",
		"1: RET mask=1",
		NULL
	};

	/* 16380 is 4095 words; 16384 is one more and needs an add of 16384; -200 fits the unscaled form and -300 does not; an 8-byte load at 4 fits unscaled and at 300 does not. */
	expect_function("offsets", ir, "f", expected);
}

/* Checks lower global local vs got: a symbol bound here is adrp and add; any other is read from its GOT slot; an address used as a base is made in a register. */
static void
test_a64_lower_global_local_vs_got(void)
{
	static const char *const ir[] = {
		"object $local_data size 16 align 8 local zero",
		"object $hid size 8 align 8 global hidden zero",
		"declare object $ext",
		"declare object $undef_hidden hidden",
		"declare object $undef_prot protected",
		"declare object $undef_weak_hidden weak hidden",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $local_data+4",
		"  v2 = globaladdr $ext+8",
		"  v3 = globaladdr $hid",
		"  v4 = load.i32 [$local_data+0] align 4",
		"  v5 = load.i32 [$ext+0] align 4",
		"  v6 = globaladdr $undef_hidden",
		"  v7 = globaladdr $undef_prot",
		"  v8 = globaladdr $undef_weak_hidden",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: ADRP v0.8, $local_data+4 pcrel",
		"1: ADD_LO12 v0.8, v0.8, $local_data+4 pcrel",
		"1: ADRP v1.8, $ext got",
		"1: LDR_GOT v1.8, v1.8, $ext got",
		"1: ADD v1.8, v1.8, $8",
		"1: ADRP v2.8, $hid pcrel",
		"1: ADD_LO12 v2.8, v2.8, $hid pcrel",
		"1: ADRP v8.8, $local_data pcrel",
		"1: ADD_LO12 v8.8, v8.8, $local_data pcrel",
		"1: LDR v3.4, [v8+0].4",
		"1: ADRP v9.8, $ext got",
		"1: LDR_GOT v9.8, v9.8, $ext got",
		"1: LDR v4.4, [v9+0].4",
		"1: ADRP v5.8, $undef_hidden pcrel",
		"1: ADD_LO12 v5.8, v5.8, $undef_hidden pcrel",
		"1: ADRP v6.8, $undef_prot got",
		"1: LDR_GOT v6.8, v6.8, $undef_prot got",
		"1: ADRP v7.8, $undef_weak_hidden got",
		"1: LDR_GOT v7.8, v7.8, $undef_weak_hidden got",
		"1: MOV %x0.8, v1.8",
		"1: RET mask=1",
		NULL
	};

	/* A static definition and a hidden one cannot be replaced, so they are reached from the program counter; an undefined symbol goes through the GOT, and its offset is added after the load. */
	expect_function("globals", ir, "f", expected);
}

/* Checks lower call direct: arguments go to x0 onward in order, constants are made in place, the result is read from x0, and the call lists the registers it reads. */
static void
test_a64_lower_call_direct(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global (i32 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = call.i32 $g(i32 v1, i64 v2, i32 7, i64 -1)",
		"  call.void $g()",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: MOV %x0.4, v0.4",
		"1: MOV %x1.8, v1.8",
		"1: MOVZ %x2.4, $7, $0",
		"1: MOVN %x3.8, $0, $0",
		"1: BL $g call, {gpr=15 fpr=0 x8=0 stack=0}",
		"1: MOV v2.4, %x0.4",
		"1: BL $g call, {gpr=0 fpr=0 x8=0 stack=0}",
		"1: MOV %x0.4, v2.4",
		"1: RET mask=1",
		NULL
	};

	/* Four integer arguments read x0 to x3 (mask 15); a call with none reads nothing. */
	expect_function("direct", ir, "f", expected);
}

/* Checks lower call indirect: the callee is a register that stays out of the argument registers. */
static void
test_a64_lower_call_indirect(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = call.i32 v1(i32 v2)",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: MOV %x0.4, v1.4",
		"1: BL v0.8, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: MOV v2.4, %x0.4",
		"1: MOV %x0.4, v2.4",
		"1: RET mask=1",
		NULL
	};

	expect_function("indirect", ir, "f", expected);
}

/* Checks lower call struct args: an aggregate in registers is loaded 8 bytes at a time into consecutive registers, a short remainder is loaded in pieces. */
static void
test_a64_lower_call_struct_args(void)
{
	static const char *const ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:f64",
		"agg A1 size 12 align 4 leaves 0:i32 4:i32 8:i32",
		"agg A2 size 3 align 1 leaves 0:i8 1:i8 2:i8",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 16 align 8 taken",
		"  slot s1 size 12 align 4 taken",
		"  slot s2 size 3 align 1 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  v3 = slotaddr s2",
		"  call.void $g(blk A0 v1, blk A1 v2, blk A2 v3, i32 7)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: ADD v0.8, [s0+0].8",
		"1: ADD v1.8, [s1+0].8",
		"1: ADD v2.8, [s2+0].8",
		"1: LDR %x0.8, [v0+0].8",
		"1: LDR %x1.8, [v0+8].8",
		"1: LDR %x2.8, [v1+0].8",
		"1: LDR %x3.4, [v1+8].4",
		"1: LDR %x4.4, [v2+0].2",
		"1: LDR v3.4, [v2+2].1",
		"1: LSL v3.4, v3.4, $16",
		"1: ORR %x4.4, %x4.4, v3.4",
		"1: MOVZ %x5.4, $7, $0",
		"1: BL $g call, {gpr=63 fpr=0 x8=0 stack=0}",
		"1: RET mask=0",
		NULL
	};

	/* {long; double} is not a floating-point aggregate, so it takes x0 and x1; 12 bytes take x2 and the low half of x3; 3 bytes are a halfword and a byte joined. */
	expect_function("aggregates", ir, "f", expected);
}

/* Checks lower call hfa: a floating-point aggregate goes member by member to consecutive V registers, and one comes back stored member by member. */
static void
test_a64_lower_call_hfa(void)
{
	static const char *const call_ir[] = {
		"agg A0 size 16 align 8 leaves 0:f64 8:f64",
		"agg A1 size 12 align 4 leaves 0:f32 4:f32 8:f32",
		"declare func $g",
		"func $f global (f64 v1) -> void {",
		"  slot s0 size 16 align 8 taken",
		"  slot s1 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = slotaddr s1",
		"  call.void $g(blk A0 v2, blk A1 v3, f64 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const call_expected[] = {
		"0: FMOV v0.8, %v0.8",
		"0: B b1",
		"1: ADD v1.8, [s0+0].8",
		"1: ADD v2.8, [s1+0].8",
		"1: LDR_FP %v0.8, [v1+0].8",
		"1: LDR_FP %v1.8, [v1+8].8",
		"1: LDR_FP %v2.4, [v2+0].4",
		"1: LDR_FP %v3.4, [v2+4].4",
		"1: LDR_FP %v4.4, [v2+8].4",
		"1: FMOV %v5.8, v0.8",
		"1: BL $g call, {gpr=0 fpr=63 x8=0 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const result_ir[] = {
		"agg A0 size 16 align 8 leaves 0:f64 8:f64",
		"declare func $g",
		"func $h global (i64 v1) -> void {",
		"b0:",
		"  call.blk $g() ret A0 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const result_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: BL $g call, {gpr=0 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.8, [v0+0].8",
		"1: STR_FP %v1.8, [v0+8].8",
		"1: RET mask=0",
		NULL
	};

	/* Two doubles then three floats then a double take v0 to v5; the result comes back in v0 and v1. */
	expect_function("hfa arguments", call_ir, "f", call_expected);
	expect_function("hfa result", result_ir, "h", result_expected);
}

/* Checks lower call indirect arg copy: a large aggregate is copied to a temporary slot and its address is the argument. */
static void
test_a64_lower_call_indirect_arg_copy(void)
{
	static const char *const ir[] = {
		"agg A0 size 24 align 8",
		"declare func $g",
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  call.void $g(blk A0 v1, i32 5)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v1.8, [v0+0].8",
		"1: STR v1.8, [s0+0].8",
		"1: LDR v1.8, [v0+8].8",
		"1: STR v1.8, [s0+8].8",
		"1: LDR v1.8, [v0+16].8",
		"1: STR v1.8, [s0+16].8",
		"1: ADD v2.8, [s0+0].8",
		"1: MOV %x0.8, v2.8",
		"1: MOVZ %x1.4, $5, $0",
		"1: BL $g call, {gpr=3 fpr=0 x8=0 stack=0}",
		"1: RET mask=0",
		NULL
	};

	/* Over 16 bytes (and not floating-point) the caller copies the object and passes the address of the copy in the next register. */
	expect_function("indirect argument", ir, "f", expected);
}

/* Checks lower return indirect x8: a result in memory is written through the address the caller passed in x8, which takes no argument register. */
static void
test_a64_lower_return_indirect_x8(void)
{
	static const char *const ir[] = {
		"agg A0 size 24 align 8",
		"func $f global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v1.8, %x8.8",
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v2.8, [v0+0].8",
		"1: STR v2.8, [v1+0].8",
		"1: LDR v2.8, [v0+8].8",
		"1: STR v2.8, [v1+8].8",
		"1: LDR v2.8, [v0+16].8",
		"1: STR v2.8, [v1+16].8",
		"1: RET mask=0",
		NULL
	};

	/* The parameter is still in x0: x8 is not an argument register. */
	expect_function("result in memory", ir, "f", expected);
}

/* Checks lower switch table: close case values become a table in a block of its own, after a range check. */
static void
test_a64_lower_switch_table(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [1: b1, 2: b2, 3: b3, 5: b1] default b4",
		"b1:",
		"  ret 10",
		"b2:",
		"  ret 20",
		"b3:",
		"  ret 30",
		"b4:",
		"  ret 40",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: UXTW v1.8, v0.4",
		"1: SUB v1.8, v1.8, $1",
		"1: CMP v1.8, $4",
		"1: BCOND hi, b5",
		"1: B b6",
		"2: MOVZ %x0.4, $10, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $20, $0",
		"3: RET mask=1",
		"4: MOVZ %x0.4, $30, $0",
		"4: RET mask=1",
		"5: MOVZ %x0.4, $40, $0",
		"5: RET mask=1",
		"6: JMP_TABLE v1.8, $0",
		"6: JT_TARGET b2",
		"6: JT_TARGET b3",
		"6: JT_TARGET b4",
		"6: JT_TARGET b5",
		"6: JT_TARGET b2",
		NULL
	};

	/* Five values from 1 to 5 are four cases over a range of five: a table of five entries indexed by value - 1, with the hole at 4 going to the default. */
	expect_function("table", ir, "f", expected);
}

/* Checks lower switch chain: a few cases, or ones far apart, are compared one by one, at the width of the value. */
static void
test_a64_lower_switch_chain(void)
{
	static const char *const wide_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [0: b1, 0xffffffff: b2] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		NULL
	};
	static const char *const wide_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: CMP v0.4, $0",
		"1: BCOND eq, b2",
		"1: B b5",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: MOVZ %x0.4, $3, $0",
		"4: RET mask=1",
		"5: CMP v0.4, $-1",
		"5: BCOND eq, b3",
		"5: B b4",
		NULL
	};
	static const char *const narrow_ir[] = {
		"func $g global (i8 v1) -> i32 {",
		"b0:",
		"  switch.i8 v1 [3: b1, 200: b2] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: UXTB v1.4, v0.4",
		"1: CMP v1.4, $3",
		"1: BCOND eq, b2",
		"1: B b5",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: MOVZ %x0.4, $3, $0",
		"4: RET mask=1",
		"5: CMP v1.4, $200",
		"5: BCOND eq, b3",
		"5: B b4",
		NULL
	};
	static const char *const sparse_ir[] = {
		"func $h global (i64 v1) -> i32 {",
		"b0:",
		"  switch.i64 v1 [1: b1, 100: b1, 1000: b1, 10000: b1] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const sparse_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: CMP v0.8, $1",
		"1: BCOND eq, b2",
		"1: B b4",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: CMP v0.8, $100",
		"4: BCOND eq, b2",
		"4: B b5",
		"5: CMP v0.8, $1000",
		"5: BCOND eq, b2",
		"5: B b6",
		"6: MOVZ v1.8, $10000, $0",
		"6: CMP v0.8, v1.8",
		"6: BCOND eq, b2",
		"6: B b3",
		NULL
	};

	/* Case values are compared as the width of the switch sees them: 0xffffffff is -1 in 32 bits and 200 stays 200 after a zero extension of an 8-bit value; four cases spread over 10000 are not a table. */
	expect_function("two cases", wide_ir, "f", wide_expected);
	expect_function("narrow", narrow_ir, "g", narrow_expected);
	expect_function("sparse", sparse_ir, "h", sparse_expected);
}

/* Checks lower memcpy inline and call: a small copy is loads and stores through one register, a large one a call to the library, and fills likewise. */
static void
test_a64_lower_memcpy_inline_and_call(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 13 align 1",
		"  memcpy [v1], [v2] size 200 align 8",
		"  memset [v1], 1 size 5 align 1",
		"  memset [v1], 0 size 20 align 4",
		"  memset [v1], 0 size 256 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: LDR v2.8, [v1+0].8",
		"1: STR v2.8, [v0+0].8",
		"1: LDR v2.4, [v1+8].4",
		"1: STR v2.4, [v0+8].4",
		"1: LDR v2.4, [v1+12].1",
		"1: STR v2.4, [v0+12].1",
		"1: MOV %x0.8, v0.8",
		"1: MOV %x1.8, v1.8",
		"1: MOVZ %x2.8, $200, $0",
		"1: BL $memcpy call, {gpr=7 fpr=0 x8=0 stack=0}",
		"1: ORR_IMM_ZR v3.8, $72340172838076673",
		"1: STR v3.4, [v0+0].4",
		"1: STR v3.4, [v0+4].1",
		"1: STR %xzr.8, [v0+0].8",
		"1: STR %xzr.8, [v0+8].8",
		"1: STR %xzr.4, [v0+16].4",
		"1: MOV %x0.8, v0.8",
		"1: MOVZ %x1.8, $0, $0",
		"1: MOVZ %x2.8, $256, $0",
		"1: BL $memset call, {gpr=7 fpr=0 x8=0 stack=0}",
		"1: RET mask=0",
		NULL
	};

	/* 13 bytes are 8 + 4 + 1; the library takes the destination, the source and the length in x0 to x2. */
	expect_function("block ops", ir, "f", expected);
}

/* Checks lower alloca: the size rounded up to 16 is taken from sp, the block's address is made after it, and over-aligned blocks are rounded further. */
static void
test_a64_lower_alloca(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = alloca v1 align 16",
		"  v3 = alloca 40 align 8",
		"  v4 = alloca v1 align 64",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: ADD v4.8, v0.8, $15",
		"1: AND v4.8, v4.8, $-16",
		"1: SUB_SP v4.8",
		"1: ALLOCA_ADDR v1.8",
		"1: MOVZ v5.8, $48, $0",
		"1: SUB_SP v5.8",
		"1: ALLOCA_ADDR v2.8",
		"1: ADD v6.8, v0.8, $79",
		"1: AND v6.8, v6.8, $-16",
		"1: SUB_SP v6.8",
		"1: ALLOCA_ADDR v3.8",
		"1: ADD v3.8, v3.8, $63",
		"1: AND v3.8, v3.8, $-64",
		"1: MOV %x0.8, v1.8",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;

	/* 15 added and the low four bits cleared round up to 16; 40 bytes round to 48 at compile time; a 64-byte alignment adds 64 to the size and rounds the address up. */
	expect_function("alloca", ir, "f", expected);

	/* The frame must then be addressed from x29, since sp moves. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered)
		CHECK_I64(fx.func.needs_frame_pointer, 1);

	fixture_close(&fx);
}

/* Checks lower vastart vaarg int: va_start fills the five fields; va_arg takes from the register save area or the stack, joining after. */
static void
test_a64_lower_vastart_vaarg_int(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, ...) -> i32 {",
		"  slot s0 size 32 align 8 taken \"ap\"",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.i32 [v2]",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STR %x0.8, [s1+0].8",
		"0: STR %x1.8, [s1+8].8",
		"0: STR %x2.8, [s1+16].8",
		"0: STR %x3.8, [s1+24].8",
		"0: STR %x4.8, [s1+32].8",
		"0: STR %x5.8, [s1+40].8",
		"0: STR %x6.8, [s1+48].8",
		"0: STR %x7.8, [s1+56].8",
		"0: STR_FP %v0.16, [s2+0].16",
		"0: STR_FP %v1.16, [s2+16].16",
		"0: STR_FP %v2.16, [s2+32].16",
		"0: STR_FP %v3.16, [s2+48].16",
		"0: STR_FP %v4.16, [s2+64].16",
		"0: STR_FP %v5.16, [s2+80].16",
		"0: STR_FP %v6.16, [s2+96].16",
		"0: STR_FP %v7.16, [s2+112].16",
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: ADD v1.8, [s0+0].8",
		"1: ADD v3.8, [s3+0].8",
		"1: STR v3.8, [v1+0].8",
		"1: ADD v4.8, [s1+64].8",
		"1: STR v4.8, [v1+8].8",
		"1: ADD v5.8, [s2+128].8",
		"1: STR v5.8, [v1+16].8",
		"1: MOVN v6.4, $55, $0",
		"1: STR v6.4, [v1+24].4",
		"1: MOVN v7.4, $127, $0",
		"1: STR v7.4, [v1+28].4",
		"1: LDR v8.4, [v1+24].4",
		"1: CMP v8.4, $0",
		"1: BCOND ge, b4",
		"1: B b2",
		"2: ADD v9.4, v8.4, $8",
		"2: STR v9.4, [v1+24].4",
		"2: CMP v9.4, $0",
		"2: BCOND gt, b4",
		"2: B b3",
		"3: LDR v10.8, [v1+8].8",
		"3: SXTW v11.8, v8.4",
		"3: ADD v12.8, v10.8, v11.8",
		"3: LDR v2.4, [v12+0].4",
		"3: B b5",
		"4: LDR v13.8, [v1+0].8",
		"4: LDR v2.4, [v13+0].4",
		"4: ADD v14.8, v13.8, $8",
		"4: STR v14.8, [v1+0].8",
		"4: B b5",
		"5: MOV %x0.4, v2.4",
		"5: RET mask=1",
		NULL
	};

	/*
	 * One named integer leaves 7 x registers: the offset is -56 and the V offset -128, both counted back from the tops of the two save areas, which are
	 * slots 1 and 2 (slot 0 is the va_list); the first unnamed stacked argument is at the start of the stacked arguments (slot 3).
	 */
	expect_function("int", ir, "f", expected);
}

/* Checks that a variadic function lowered with no floating-point register allowed saves none of them, and has no V save area to point at. */
static void
test_a64_lower_vastart_general_regs_only(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, ...) -> i32 {",
		"  slot s0 size 32 align 8 taken \"ap\"",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.i32 [v2]",
		"  ret v3",
		"}",
		NULL
	};
	struct fixture fx;
	struct zc_buf actual;
	const char *text;

	/* The same function as the integer case of the lowering above, with the features set before it is lowered. */
	fixture_parse(&fx, ir);
	if (fx.parsed) {
		fx.module.features |= ZC_FEAT_GENERAL_REGS_ONLY;
		fixture_lower(&fx, "f");
	}
	if (fx.lowered) {
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.func);
		zc_buf_putc(&actual, 0);
		text = (const char *)actual.data;

		/* The eight x registers are saved and no V register is; the V top and the V offset of the list are zero. */
		CHECK(strstr(text, "STR %x7.8, [s1+56].8") != NULL);
		CHECK(strstr(text, "STR_FP") == NULL);
		CHECK(strstr(text, "STR %xzr.8, [v1+16].8") != NULL);
		CHECK(strstr(text, "STR %xzr.4, [v1+28].4") != NULL);
		zc_buf_free(&actual);
	}
	fixture_close(&fx);
}

/* Checks lower vaarg hfa: the members of a floating-point aggregate are 16 bytes apart in the save area and contiguous on the stack. */
static void
test_a64_lower_vaarg_hfa(void)
{
	static const char *const ir[] = {
		"agg A0 size 16 align 8 leaves 0:f64 8:f64",
		"func $f global (...) -> void {",
		"  slot s0 size 32 align 8 taken",
		"  slot s1 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  vastart [v1]",
		"  vaarg.blk A0 [v1], [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STR %x0.8, [s2+0].8",
		"0: STR %x1.8, [s2+8].8",
		"0: STR %x2.8, [s2+16].8",
		"0: STR %x3.8, [s2+24].8",
		"0: STR %x4.8, [s2+32].8",
		"0: STR %x5.8, [s2+40].8",
		"0: STR %x6.8, [s2+48].8",
		"0: STR %x7.8, [s2+56].8",
		"0: STR_FP %v0.16, [s3+0].16",
		"0: STR_FP %v1.16, [s3+16].16",
		"0: STR_FP %v2.16, [s3+32].16",
		"0: STR_FP %v3.16, [s3+48].16",
		"0: STR_FP %v4.16, [s3+64].16",
		"0: STR_FP %v5.16, [s3+80].16",
		"0: STR_FP %v6.16, [s3+96].16",
		"0: STR_FP %v7.16, [s3+112].16",
		"0: B b1",
		"1: ADD v0.8, [s0+0].8",
		"1: ADD v1.8, [s1+0].8",
		"1: ADD v2.8, [s4+0].8",
		"1: STR v2.8, [v0+0].8",
		"1: ADD v3.8, [s2+64].8",
		"1: STR v3.8, [v0+8].8",
		"1: ADD v4.8, [s3+128].8",
		"1: STR v4.8, [v0+16].8",
		"1: MOVN v5.4, $63, $0",
		"1: STR v5.4, [v0+24].4",
		"1: MOVN v6.4, $127, $0",
		"1: STR v6.4, [v0+28].4",
		"1: LDR v7.4, [v0+28].4",
		"1: CMP v7.4, $0",
		"1: BCOND ge, b4",
		"1: B b2",
		"2: ADD v8.4, v7.4, $32",
		"2: STR v8.4, [v0+28].4",
		"2: CMP v8.4, $0",
		"2: BCOND gt, b4",
		"2: B b3",
		"3: LDR v9.8, [v0+16].8",
		"3: SXTW v10.8, v7.4",
		"3: ADD v11.8, v9.8, v10.8",
		"3: LDR v12.8, [v11+0].8",
		"3: STR v12.8, [v1+0].8",
		"3: LDR v13.8, [v11+16].8",
		"3: STR v13.8, [v1+8].8",
		"3: B b5",
		"4: LDR v14.8, [v0+0].8",
		"4: LDR v15.8, [v14+0].8",
		"4: STR v15.8, [v1+0].8",
		"4: LDR v15.8, [v14+8].8",
		"4: STR v15.8, [v1+8].8",
		"4: ADD v16.8, v14.8, $16",
		"4: STR v16.8, [v0+0].8",
		"4: B b5",
		"5: RET mask=0",
		NULL
	};

	/* No named argument leaves the full -64 and -128; two doubles need 32 of the V area (16 bytes a register) and are gathered into the object. */
	expect_function("hfa", ir, "f", expected);
}

/* Checks lower vaarg passed list: a function that is not variadic reads from a va_list its caller started and passed in, using only the fields of that list. */
static void
test_a64_lower_vaarg_passed_list(void)
{
	static const char *const int_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = vaarg.i32 [v1]",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const int_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v2.4, [v0+24].4",
		"1: CMP v2.4, $0",
		"1: BCOND ge, b4",
		"1: B b2",
		"2: ADD v3.4, v2.4, $8",
		"2: STR v3.4, [v0+24].4",
		"2: CMP v3.4, $0",
		"2: BCOND gt, b4",
		"2: B b3",
		"3: LDR v4.8, [v0+8].8",
		"3: SXTW v5.8, v2.4",
		"3: ADD v6.8, v4.8, v5.8",
		"3: LDR v1.4, [v6+0].4",
		"3: B b5",
		"4: LDR v7.8, [v0+0].8",
		"4: LDR v1.4, [v7+0].4",
		"4: ADD v8.8, v7.8, $8",
		"4: STR v8.8, [v0+0].8",
		"4: B b5",
		"5: MOV %x0.4, v1.4",
		"5: RET mask=1",
		NULL
	};
	static const char *const double_ir[] = {
		"func $d global (i64 v1) -> void {",
		"b0:",
		"  v2 = vaarg.f64 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v2.4, [v0+28].4",
		"1: CMP v2.4, $0",
		"1: BCOND ge, b4",
		"1: B b2",
		"2: ADD v3.4, v2.4, $16",
		"2: STR v3.4, [v0+28].4",
		"2: CMP v3.4, $0",
		"2: BCOND gt, b4",
		"2: B b3",
		"3: LDR v4.8, [v0+16].8",
		"3: SXTW v5.8, v2.4",
		"3: ADD v6.8, v4.8, v5.8",
		"3: LDR_FP v1.8, [v6+0].8",
		"3: B b5",
		"4: LDR v7.8, [v0+0].8",
		"4: LDR_FP v1.8, [v7+0].8",
		"4: ADD v8.8, v7.8, $8",
		"4: STR v8.8, [v0+0].8",
		"4: B b5",
		"5: RET mask=0",
		NULL
	};

	/* The general-register offset is at +24 and its top at +8; the vector offset is at +28 and its top at +16; the stack pointer is at +0. No save area is stored. */
	expect_function("passed list int", int_ir, "f", int_expected);
	expect_function("passed list double", double_ir, "d", double_expected);
}

/* Checks lower copy const branch: copies of each operand kind, constants, branches on a constant, an unreachable block and the va_list copy and end. */
static void
test_a64_lower_copy_const_branch(void)
{
	static const char *const copy_ir[] = {
		"object $data size 8 align 8 local zero",
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = copy.i32 v1",
		"  v3 = copy.i32 5",
		"  v4 = copy.i64 $data+4",
		"  v5 = const.i32 100000",
		"  v6 = const.i64 -2",
		"  cbr 1, b1, b2",
		"b1:",
		"  br b3",
		"b2:",
		"  unreachable",
		"b3:",
		"  cbr 0, b2, b4",
		"b4:",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const copy_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: MOV v1.4, v0.4",
		"1: MOVZ v2.4, $5, $0",
		"1: ADRP v3.8, $data+4 pcrel",
		"1: ADD_LO12 v3.8, v3.8, $data+4 pcrel",
		"1: MOVZ v4.4, $34464, $0",
		"1: MOVK v4.4, $1, $16",
		"1: MOVN v5.8, $1, $0",
		"1: B b2",
		"2: B b4",
		"3: B b3",
		"4: B b5",
		"5: MOV %x0.4, v1.4",
		"5: RET mask=1",
		NULL
	};
	static const char *const va_ir[] = {
		"func $g global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  vacopy [v1], [v2]",
		"  vaend [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const va_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: LDR v2.8, [v1+0].8",
		"1: STR v2.8, [v0+0].8",
		"1: LDR v2.8, [v1+8].8",
		"1: STR v2.8, [v0+8].8",
		"1: LDR v2.8, [v1+16].8",
		"1: STR v2.8, [v0+16].8",
		"1: LDR v2.8, [v1+24].8",
		"1: STR v2.8, [v0+24].8",
		"1: RET mask=0",
		NULL
	};

	/* 100000 is 0x186a0: two chunks; a branch on a constant is a jump; an unreachable block jumps to itself; a va_list is 32 bytes. */
	expect_function("copy const", copy_ir, "f", copy_expected);
	expect_function("va_list copy", va_ir, "g", va_expected);
}

/* Checks lower entry params: parameters come from registers, from the caller's stack, or by address, and an aggregate is rebuilt in its slot. */
static void
test_a64_lower_entry_params(void)
{
	struct fixture fx;
	static const char *const stack_ir[] = {
		"func $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8, i32 v9, f64 v10) -> i32 {",
		"b0:",
		"  ret v9",
		"}",
		NULL
	};
	static const char *const stack_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.4, %x2.4",
		"0: MOV v3.4, %x3.4",
		"0: MOV v4.4, %x4.4",
		"0: MOV v5.4, %x5.4",
		"0: MOV v6.4, %x6.4",
		"0: MOV v7.4, %x7.4",
		"0: FMOV v9.8, %v0.8",
		"0: LDR v8.4, [s0+0].4",
		"0: B b1",
		"1: MOV %x0.4, v8.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const aggregate_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"agg A1 size 16 align 8 leaves 0:f64 8:f64",
		"agg A2 size 24 align 8",
		"func $g global (blk A0 s0, blk A1 s1, blk A2 s2, f64 v1) -> void {",
		"  slot s0 size 16 align 8 taken",
		"  slot s1 size 16 align 8 taken",
		"  slot s2 size 24 align 8 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const aggregate_expected[] = {
		"0: STR %x0.8, [s0+0].8",
		"0: STR %x1.8, [s0+8].8",
		"0: STR_FP %v0.8, [s1+0].8",
		"0: STR_FP %v1.8, [s1+8].8",
		"0: MOV v1.8, %x2.8",
		"0: FMOV v0.8, %v2.8",
		"0: LDR v2.8, [v1+0].8",
		"0: STR v2.8, [s2+0].8",
		"0: LDR v2.8, [v1+8].8",
		"0: STR v2.8, [s2+8].8",
		"0: LDR v2.8, [v1+16].8",
		"0: STR v2.8, [s2+16].8",
		"0: B b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const long_double_ir[] = {
		"func $h global (f128 v1, i64 v2) -> void {",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const long_double_expected[] = {
		"0: STR_FP %v0.16, [s0+0].16",
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const large_ir[] = {
		"agg A0 size 160 align 8",
		"func $m global (blk A0 s0, i64 v1, f64 v2) -> i64 {",
		"  slot s0 size 160 align 8 taken",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const large_expected[] = {
		"0: MOV v2.8, %x0.8",
		"0: MOV v0.8, %x1.8",
		"0: FMOV v1.8, %v0.8",
		"0: ADD v3.8, [s0+0].8",
		"0: MOV %x0.8, v3.8",
		"0: MOV %x1.8, v2.8",
		"0: MOVZ %x2.8, $160, $0",
		"0: BL $memcpy call, {gpr=7 fpr=0 x8=0 stack=0}",
		"0: B b1",
		"1: MOV %x0.8, v0.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const odd_ir[] = {
		"agg A0 size 3 align 1 leaves 0:i8 1:i8 2:i8",
		"func $k global (blk A0 s0) -> void {",
		"  slot s0 size 3 align 1 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const odd_expected[] = {
		"0: STR %x0.4, [s0+0].2",
		"0: LSR v0.4, %x0.4, $16",
		"0: STR v0.4, [s0+2].1",
		"0: B b1",
		"1: RET mask=0",
		NULL
	};

	/* The ninth integer is the first stacked argument (a slot of no size stands for it) while the double still takes v0; the stack position of the integer is 0. */
	expect_function("stack", stack_ir, "f", stack_expected);

	/* {long, long} takes x0 and x1; two doubles take v0 and v1; 24 bytes come by address in x2 and are copied; the next floating-point parameter is v2. */
	expect_function("aggregates", aggregate_ir, "g", aggregate_expected);

	/* An aggregate copied by memcpy comes after every register is read: memcpy destroys x0 to x2 and v0. */
	expect_function("large aggregate", large_ir, "m", large_expected);

	/* A long double arrives whole in q0 and lives in a slot. */
	expect_function("long double", long_double_ir, "h", long_double_expected);

	/* Three bytes in a register are stored as a halfword and a byte, not as 8. */
	expect_function("odd size", odd_ir, "k", odd_expected);

	/* The slot of that parameter is a whole number of 8-byte words, since the registers fill it a word at a time. */
	fixture_parse(&fx, odd_ir);
	if (fx.parsed)
		fixture_lower(&fx, "k");

	if (fx.lowered)
		check_slot(&fx.func, 0, 8, 1);

	fixture_close(&fx);
}

/* Checks lower call stack args: arguments past the registers are stored at the stack pointer in order, 8 bytes each, before the register ones. */
static void
test_a64_lower_call_stack_args(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global (i64 v1, f64 v2) -> void {",
		"b0:",
		"  call.void $g(i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i32 7, i64 0, f64 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: FMOV v1.8, %v0.8",
		"0: B b1",
		"1: MOVZ v2.4, $7, $0",
		"1: STR v2.4, [%sp+0].4",
		"1: STR %xzr.8, [%sp+8].8",
		"1: MOV %x0.8, v0.8",
		"1: MOV %x1.8, v0.8",
		"1: MOV %x2.8, v0.8",
		"1: MOV %x3.8, v0.8",
		"1: MOV %x4.8, v0.8",
		"1: MOV %x5.8, v0.8",
		"1: MOV %x6.8, v0.8",
		"1: MOV %x7.8, v0.8",
		"1: FMOV %v0.8, v1.8",
		"1: BL $g call, {gpr=255 fpr=1 x8=0 stack=16}",
		"1: RET mask=0",
		NULL
	};

	static const char *const float_ir[] = {
		"declare func $g",
		"func $h global (f64 v1, f32 v2) -> void {",
		"b0:",
		"  call.void $g(f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f32 v2)",
		"  ret",
		"}",
		NULL
	};

	static const char *const float_expected[] = {
		"0: FMOV v0.8, %v0.8",
		"0: FMOV v1.4, %v1.4",
		"0: B b1",
		"1: STR_FP v0.8, [%sp+0].8",
		"1: STR_FP v1.4, [%sp+8].4",
		"1: FMOV %v0.8, v0.8",
		"1: FMOV %v1.8, v0.8",
		"1: FMOV %v2.8, v0.8",
		"1: FMOV %v3.8, v0.8",
		"1: FMOV %v4.8, v0.8",
		"1: FMOV %v5.8, v0.8",
		"1: FMOV %v6.8, v0.8",
		"1: FMOV %v7.8, v0.8",
		"1: BL $g call, {gpr=0 fpr=255 x8=0 stack=16}",
		"1: RET mask=0",
		NULL
	};

	/* The ninth and tenth integers go to [sp] and [sp+8]; the call reads x0 to x7 and v0 and has 16 bytes of stack. */
	expect_function("stack arguments", ir, "f", expected);

	/* Floating-point arguments past v7 are stored from their V registers at their own width, 8 bytes apart. */
	expect_function("stacked floating-point", float_ir, "h", float_expected);
}

/* Checks lower return values: each kind of result goes to its registers, and the return lists the registers it reads. */
static void
test_a64_lower_return_values(void)
{
	static const char *const double_ir[] = {
		"func $f global (f64 v1) -> f64 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: FMOV v0.8, %v0.8",
		"0: B b1",
		"1: FMOV %v0.8, v0.8",
		"1: RET mask=16",
		NULL
	};
	static const char *const floats_ir[] = {
		"agg A0 size 12 align 4 leaves 0:f32 4:f32 8:f32",
		"func $g global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const floats_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR_FP %v0.4, [v0+0].4",
		"1: LDR_FP %v1.4, [v0+4].4",
		"1: LDR_FP %v2.4, [v0+8].4",
		"1: RET mask=48",
		NULL
	};
	static const char *const pair_ir[] = {
		"agg A0 size 12 align 4 leaves 0:i32 4:i32 8:i32",
		"func $h global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const pair_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR %x0.8, [v0+0].8",
		"1: LDR %x1.4, [v0+8].4",
		"1: RET mask=2",
		NULL
	};
	struct fixture fx;
	static const char *const long_double_ir[] = {
		"func $k global (f128 v1) -> f128 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const long_double_expected[] = {
		"0: STR_FP %v0.16, [s0+0].16",
		"0: B b1",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: RET mask=16",
		NULL
	};

	/* A double returns in v0 (one V register: the mask is 1 << 4), an aggregate of three floats in v0 to v2, 12 bytes in x0 and half of x1, a long double whole in q0. */
	expect_function("double", double_ir, "f", double_expected);
	expect_function("floats", floats_ir, "g", floats_expected);
	expect_function("integers", pair_ir, "h", pair_expected);
	expect_function("long double", long_double_ir, "k", long_double_expected);

	/* The slot of a long double is 16 bytes aligned to 16. */
	fixture_parse(&fx, long_double_ir);
	if (fx.parsed)
		fixture_lower(&fx, "k");

	if (fx.lowered)
		check_slot(&fx.func, 0, 16, 16);

	fixture_close(&fx);
}

/* Checks lower call results: a result is taken from x0 or v0, an aggregate is stored by its registers, and one in memory is passed by x8. */
static void
test_a64_lower_call_results(void)
{
	static const char *const ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"agg A1 size 24 align 8",
		"declare func $g",
		"func $f global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  v3 = call.f64 $g()",
		"  v4 = call.f128 $g()",
		"  call.blk $g() ret A0 [v1]",
		"  call.blk $g() ret A1 [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: BL $g call, {gpr=0 fpr=0 x8=0 stack=0}",
		"1: FMOV v2.8, %v0.8",
		"1: BL $g call, {gpr=0 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s0+0].16",
		"1: BL $g call, {gpr=0 fpr=0 x8=0 stack=0}",
		"1: STR %x0.8, [v0+0].8",
		"1: STR %x1.8, [v0+8].8",
		"1: MOV %x8.8, v1.8",
		"1: BL $g call, {gpr=0 fpr=0 x8=1 stack=0}",
		"1: RET mask=0",
		NULL
	};

	/* A result in memory is passed as the address in x8, which the call reads, and nothing is taken afterwards. */
	expect_function("results", ir, "f", expected);
}

/* Checks lower binary shapes: a constant first operand of a difference is made in a register, and a unary operation reads its operand once. */
static void
test_a64_lower_unary_and_constant_left(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = sub.i32 10, v1",
		"  v3 = neg.i32 v2",
		"  v4 = not.i32 v3",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: MOVZ v4.4, $10, $0",
		"1: SUB v1.4, v4.4, v0.4",
		"1: NEG v2.4, v1.4",
		"1: MVN v3.4, v2.4",
		"1: MOV %x0.4, v3.4",
		"1: RET mask=1",
		NULL
	};

	/* The difference has no immediate form with the constant first, so 10 is made first. */
	expect_function("unary", ir, "f", expected);
}

/* Checks lower switch shapes: a constant selector, tables at each width and over a start that is not an immediate, the density limit of a table, and a far last case. */
static void
test_a64_lower_switch_shapes(void)
{
	static const char *const constant_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  switch.i32 3 [1: b1, 3: b2, 5: b1] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		"func $g global () -> i32 {",
		"b0:",
		"  switch.i32 4 [1: b1, 3: b2, 5: b1] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		NULL
	};
	static const char *const constant_f_expected[] = {
		"0: B b1",
		"1: B b3",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: MOVZ %x0.4, $3, $0",
		"4: RET mask=1",
		NULL
	};
	static const char *const constant_g_expected[] = {
		"0: B b1",
		"1: B b4",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: MOVZ %x0.4, $3, $0",
		"4: RET mask=1",
		NULL
	};
	static const char *const half_ir[] = {
		"func $f global (i16 v1) -> i32 {",
		"b0:",
		"  switch.i16 v1 [10: b1, 11: b2, 12: b3, 13: b1] default b4",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"b4:",
		"  ret 4",
		"}",
		"func $g global (i8 v1) -> i32 {",
		"b0:",
		"  switch.i8 v1 [250: b1, 251: b2, 252: b3, 253: b1] default b4",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"b4:",
		"  ret 4",
		"}",
		NULL
	};
	static const char *const half_f_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: UXTH v1.4, v0.4",
		"1: SUB v1.8, v1.8, $10",
		"1: CMP v1.8, $3",
		"1: BCOND hi, b5",
		"1: B b6",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: MOVZ %x0.4, $3, $0",
		"4: RET mask=1",
		"5: MOVZ %x0.4, $4, $0",
		"5: RET mask=1",
		"6: JMP_TABLE v1.8, $0",
		"6: JT_TARGET b2",
		"6: JT_TARGET b3",
		"6: JT_TARGET b4",
		"6: JT_TARGET b2",
		NULL
	};
	static const char *const half_g_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: UXTB v1.4, v0.4",
		"1: SUB v1.8, v1.8, $250",
		"1: CMP v1.8, $3",
		"1: BCOND hi, b5",
		"1: B b6",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: MOVZ %x0.4, $3, $0",
		"4: RET mask=1",
		"5: MOVZ %x0.4, $4, $0",
		"5: RET mask=1",
		"6: JMP_TABLE v1.8, $0",
		"6: JT_TARGET b2",
		"6: JT_TARGET b3",
		"6: JT_TARGET b4",
		"6: JT_TARGET b2",
		NULL
	};
	static const char *const big_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  switch.i64 v1 [100000: b1, 100001: b2, 100002: b3, 100003: b1] default b4",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"b4:",
		"  ret 4",
		"}",
		NULL
	};
	static const char *const big_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: MOV v1.8, v0.8",
		"1: MOVZ v2.8, $34464, $0",
		"1: MOVK v2.8, $1, $16",
		"1: SUB v1.8, v1.8, v2.8",
		"1: CMP v1.8, $3",
		"1: BCOND hi, b5",
		"1: B b6",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: MOVZ %x0.4, $3, $0",
		"4: RET mask=1",
		"5: MOVZ %x0.4, $4, $0",
		"5: RET mask=1",
		"6: JMP_TABLE v1.8, $0",
		"6: JT_TARGET b2",
		"6: JT_TARGET b3",
		"6: JT_TARGET b4",
		"6: JT_TARGET b2",
		NULL
	};
	static const char *const far_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [1: b1, 2: b1, 3: b1, 1000: b1] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const far_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: CMP v0.4, $1",
		"1: BCOND eq, b2",
		"1: B b4",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: CMP v0.4, $2",
		"4: BCOND eq, b2",
		"4: B b5",
		"5: CMP v0.4, $3",
		"5: BCOND eq, b2",
		"5: B b6",
		"6: CMP v0.4, $1000",
		"6: BCOND eq, b2",
		"6: B b3",
		NULL
	};
	static const char *const dense_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [0: b1, 1: b1, 2: b1, 11: b1] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const dense_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: UXTW v1.8, v0.4",
		"1: CMP v1.8, $11",
		"1: BCOND hi, b3",
		"1: B b4",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: JMP_TABLE v1.8, $0",
		"4: JT_TARGET b2",
		"4: JT_TARGET b2",
		"4: JT_TARGET b2",
		"4: JT_TARGET b3",
		"4: JT_TARGET b3",
		"4: JT_TARGET b3",
		"4: JT_TARGET b3",
		"4: JT_TARGET b3",
		"4: JT_TARGET b3",
		"4: JT_TARGET b3",
		"4: JT_TARGET b3",
		"4: JT_TARGET b2",
		NULL
	};

	/* A switch on a constant is a jump to the block of the matching case, or the default. */
	expect_function("constant match", constant_ir, "f", constant_f_expected);
	expect_function("constant default", constant_ir, "g", constant_g_expected);

	/* The value is zero-extended by its own width into the table index, and the first case is subtracted. */
	expect_function("16-bit table", half_ir, "f", half_f_expected);
	expect_function("8-bit table", half_ir, "g", half_g_expected);

	/* A first case that an immediate cannot hold is made in a register first; a 64-bit value needs no extension. */
	expect_function("big first case", big_ir, "f", big_expected);

	/* The last case is far from the others: not a table. */
	expect_function("far last case", far_ir, "f", far_expected);

	/* Twelve entries for four cases is the densest allowed: a table, with the holes going to the default. */
	expect_function("dense limit", dense_ir, "f", dense_expected);
}

/* Checks lower block sizes: the pieces of an inline copy and fill, the size at which the library takes over, and a fill with a byte in a register. */
static void
test_a64_lower_block_sizes(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i32 v3) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 7 align 1",
		"  memset [v1], 9 size 3 align 1",
		"  memset [v1], v3 size 8 align 1",
		"  memcpy [v1], [v2] size 129 align 8",
		"  memset [v1], 0 size 128 align 8",
		"  memset [v1], 0 size 6 align 1",
		"  memset [v1], v3 size 256 align 1",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: MOV v2.4, %x2.4",
		"0: B b1",
		"1: LDR v3.4, [v1+0].4",
		"1: STR v3.4, [v0+0].4",
		"1: LDR v3.4, [v1+4].2",
		"1: STR v3.4, [v0+4].2",
		"1: LDR v3.4, [v1+6].1",
		"1: STR v3.4, [v0+6].1",
		"1: MOVZ v4.8, $2313, $0",
		"1: MOVK v4.8, $2313, $16",
		"1: MOVK v4.8, $2313, $32",
		"1: MOVK v4.8, $2313, $48",
		"1: STR v4.4, [v0+0].2",
		"1: STR v4.4, [v0+2].1",
		"1: UXTB v5.4, v2.4",
		"1: ORR_IMM_ZR v6.8, $72340172838076673",
		"1: MUL v5.8, v5.8, v6.8",
		"1: STR v5.8, [v0+0].8",
		"1: MOV %x0.8, v0.8",
		"1: MOV %x1.8, v1.8",
		"1: MOVZ %x2.8, $129, $0",
		"1: BL $memcpy call, {gpr=7 fpr=0 x8=0 stack=0}",
		"1: STR %xzr.8, [v0+0].8",
		"1: STR %xzr.8, [v0+8].8",
		"1: STR %xzr.8, [v0+16].8",
		"1: STR %xzr.8, [v0+24].8",
		"1: STR %xzr.8, [v0+32].8",
		"1: STR %xzr.8, [v0+40].8",
		"1: STR %xzr.8, [v0+48].8",
		"1: STR %xzr.8, [v0+56].8",
		"1: STR %xzr.8, [v0+64].8",
		"1: STR %xzr.8, [v0+72].8",
		"1: STR %xzr.8, [v0+80].8",
		"1: STR %xzr.8, [v0+88].8",
		"1: STR %xzr.8, [v0+96].8",
		"1: STR %xzr.8, [v0+104].8",
		"1: STR %xzr.8, [v0+112].8",
		"1: STR %xzr.8, [v0+120].8",
		"1: STR %xzr.4, [v0+0].4",
		"1: STR %xzr.4, [v0+4].2",
		"1: MOV %x0.8, v0.8",
		"1: MOV %x1.4, v2.4",
		"1: MOVZ %x2.8, $256, $0",
		"1: BL $memset call, {gpr=7 fpr=0 x8=0 stack=0}",
		"1: RET mask=0",
		NULL
	};

	/* 7 bytes are 4 + 2 + 1; 0x09 repeated is not a run of ones, so it is built by chunks; a byte in a register is multiplied by 0x0101010101010101; 129 bytes are the library's and 128 are not. */
	expect_function("block sizes", ir, "f", expected);
}

/* Checks lower call big copy: a large aggregate copied to its temporary slot goes through the library, and the slot's address is made for it. */
static void
test_a64_lower_call_big_copy(void)
{
	static const char *const ir[] = {
		"agg A0 size 200 align 8",
		"declare func $g",
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: ADD v1.8, [s0+0].8",
		"1: MOV %x0.8, v1.8",
		"1: MOV %x1.8, v0.8",
		"1: MOVZ %x2.8, $200, $0",
		"1: BL $memcpy call, {gpr=7 fpr=0 x8=0 stack=0}",
		"1: ADD v2.8, [s0+0].8",
		"1: MOV %x0.8, v2.8",
		"1: BL $g call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: RET mask=0",
		NULL
	};

	expect_function("big copy", ir, "f", expected);
}

/* Checks lower entry stack shapes: two stacked parameters follow one another, and an aggregate passed by address with its pointer on the stack is copied from there. */
static void
test_a64_lower_entry_stack_shapes(void)
{
	static const char *const two_ir[] = {
		"func $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8, i32 v9, i32 v10) -> i32 {",
		"b0:",
		"  ret v10",
		"}",
		NULL
	};
	static const char *const two_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.4, %x2.4",
		"0: MOV v3.4, %x3.4",
		"0: MOV v4.4, %x4.4",
		"0: MOV v5.4, %x5.4",
		"0: MOV v6.4, %x6.4",
		"0: MOV v7.4, %x7.4",
		"0: LDR v8.4, [s0+0].4",
		"0: LDR v9.4, [s0+8].4",
		"0: B b1",
		"1: MOV %x0.4, v9.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const pointer_ir[] = {
		"agg A0 size 24 align 8",
		"func $g global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, blk A0 s0) -> void {",
		"  slot s0 size 24 align 8 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const pointer_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: MOV v2.8, %x2.8",
		"0: MOV v3.8, %x3.8",
		"0: MOV v4.8, %x4.8",
		"0: MOV v5.8, %x5.8",
		"0: MOV v6.8, %x6.8",
		"0: MOV v7.8, %x7.8",
		"0: LDR v8.8, [s1+0].8",
		"0: LDR v9.8, [v8+0].8",
		"0: STR v9.8, [s0+0].8",
		"0: LDR v9.8, [v8+8].8",
		"0: STR v9.8, [s0+8].8",
		"0: LDR v9.8, [v8+16].8",
		"0: STR v9.8, [s0+16].8",
		"0: B b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const long_double_ir[] = {
		"declare func $g",
		"func $f global (f128 v1, f64 v2) -> void {",
		"b0:",
		"  call.void $g(f128 v1, f128 v1)",
		"  call.void $g(f64 v2, f64 v2, f64 v2, f64 v2, f64 v2, f64 v2, f64 v2, f64 v2, f128 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const long_double_expected[] = {
		"0: STR_FP %v0.16, [s0+0].16",
		"0: FMOV v0.8, %v1.8",
		"0: B b1",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: LDR_FP %v1.16, [s0+0].16",
		"1: BL $g call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: LDR v1.8, [s0+0].8",
		"1: STR v1.8, [%sp+0].8",
		"1: LDR v1.8, [s0+8].8",
		"1: STR v1.8, [%sp+8].8",
		"1: FMOV %v0.8, v0.8",
		"1: FMOV %v1.8, v0.8",
		"1: FMOV %v2.8, v0.8",
		"1: FMOV %v3.8, v0.8",
		"1: FMOV %v4.8, v0.8",
		"1: FMOV %v5.8, v0.8",
		"1: FMOV %v6.8, v0.8",
		"1: FMOV %v7.8, v0.8",
		"1: BL $g call, {gpr=0 fpr=255 x8=0 stack=16}",
		"1: RET mask=0",
		NULL
	};

	/* The second stacked integer is 8 bytes after the first and still in the same slot of the caller's arguments. */
	expect_function("two stacked", two_ir, "f", two_expected);

	/* The pointer is the ninth argument; the entry slot comes after the parameter's own slot. */
	expect_function("pointer on the stack", pointer_ir, "g", pointer_expected);

	/* A long double in a register is loaded whole into q registers; one past the eight V registers is copied to the stack at 16-byte alignment. */
	expect_function("long double arguments", long_double_ir, "f", long_double_expected);
}

/* Checks lower va_arg shapes: a large aggregate through its pointer, a 16-aligned aggregate and a long double rounded up on both paths. */
static void
test_a64_lower_vaarg_shapes(void)
{
	static const char *const indirect_ir[] = {
		"agg A0 size 24 align 8",
		"func $f global (i64 v1, i64 v2, ...) -> void {",
		"b0:",
		"  vastart [v1]",
		"  vaarg.blk A0 [v1], [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char *const indirect_expected[] = {
		"0: STR %x0.8, [s0+0].8",
		"0: STR %x1.8, [s0+8].8",
		"0: STR %x2.8, [s0+16].8",
		"0: STR %x3.8, [s0+24].8",
		"0: STR %x4.8, [s0+32].8",
		"0: STR %x5.8, [s0+40].8",
		"0: STR %x6.8, [s0+48].8",
		"0: STR %x7.8, [s0+56].8",
		"0: STR_FP %v0.16, [s1+0].16",
		"0: STR_FP %v1.16, [s1+16].16",
		"0: STR_FP %v2.16, [s1+32].16",
		"0: STR_FP %v3.16, [s1+48].16",
		"0: STR_FP %v4.16, [s1+64].16",
		"0: STR_FP %v5.16, [s1+80].16",
		"0: STR_FP %v6.16, [s1+96].16",
		"0: STR_FP %v7.16, [s1+112].16",
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: ADD v2.8, [s2+0].8",
		"1: STR v2.8, [v0+0].8",
		"1: ADD v3.8, [s0+64].8",
		"1: STR v3.8, [v0+8].8",
		"1: ADD v4.8, [s1+128].8",
		"1: STR v4.8, [v0+16].8",
		"1: MOVN v5.4, $47, $0",
		"1: STR v5.4, [v0+24].4",
		"1: MOVN v6.4, $127, $0",
		"1: STR v6.4, [v0+28].4",
		"1: LDR v7.4, [v0+24].4",
		"1: CMP v7.4, $0",
		"1: BCOND ge, b4",
		"1: B b2",
		"2: ADD v8.4, v7.4, $8",
		"2: STR v8.4, [v0+24].4",
		"2: CMP v8.4, $0",
		"2: BCOND gt, b4",
		"2: B b3",
		"3: LDR v9.8, [v0+8].8",
		"3: SXTW v10.8, v7.4",
		"3: ADD v11.8, v9.8, v10.8",
		"3: LDR v12.8, [v11+0].8",
		"3: LDR v13.8, [v12+0].8",
		"3: STR v13.8, [v1+0].8",
		"3: LDR v13.8, [v12+8].8",
		"3: STR v13.8, [v1+8].8",
		"3: LDR v13.8, [v12+16].8",
		"3: STR v13.8, [v1+16].8",
		"3: B b5",
		"4: LDR v14.8, [v0+0].8",
		"4: LDR v15.8, [v14+0].8",
		"4: LDR v16.8, [v15+0].8",
		"4: STR v16.8, [v1+0].8",
		"4: LDR v16.8, [v15+8].8",
		"4: STR v16.8, [v1+8].8",
		"4: LDR v16.8, [v15+16].8",
		"4: STR v16.8, [v1+16].8",
		"4: ADD v17.8, v14.8, $8",
		"4: STR v17.8, [v0+0].8",
		"4: B b5",
		"5: RET mask=0",
		NULL
	};
	static const char *const aligned_ir[] = {
		"agg A0 size 16 align 16 leaves 0:i64 8:i64",
		"func $g global (i64 v1, i64 v2, ...) -> void {",
		"b0:",
		"  vaarg.blk A0 [v1], [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char *const aligned_expected[] = {
		"0: STR %x0.8, [s0+0].8",
		"0: STR %x1.8, [s0+8].8",
		"0: STR %x2.8, [s0+16].8",
		"0: STR %x3.8, [s0+24].8",
		"0: STR %x4.8, [s0+32].8",
		"0: STR %x5.8, [s0+40].8",
		"0: STR %x6.8, [s0+48].8",
		"0: STR %x7.8, [s0+56].8",
		"0: STR_FP %v0.16, [s1+0].16",
		"0: STR_FP %v1.16, [s1+16].16",
		"0: STR_FP %v2.16, [s1+32].16",
		"0: STR_FP %v3.16, [s1+48].16",
		"0: STR_FP %v4.16, [s1+64].16",
		"0: STR_FP %v5.16, [s1+80].16",
		"0: STR_FP %v6.16, [s1+96].16",
		"0: STR_FP %v7.16, [s1+112].16",
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: LDR v2.4, [v0+24].4",
		"1: CMP v2.4, $0",
		"1: BCOND ge, b4",
		"1: B b2",
		"2: ADD v3.4, v2.4, $15",
		"2: AND v3.4, v3.4, $4294967280",
		"2: ADD v4.4, v3.4, $16",
		"2: STR v4.4, [v0+24].4",
		"2: CMP v4.4, $0",
		"2: BCOND gt, b4",
		"2: B b3",
		"3: LDR v5.8, [v0+8].8",
		"3: SXTW v6.8, v3.4",
		"3: ADD v7.8, v5.8, v6.8",
		"3: LDR v8.8, [v7+0].8",
		"3: STR v8.8, [v1+0].8",
		"3: LDR v8.8, [v7+8].8",
		"3: STR v8.8, [v1+8].8",
		"3: B b5",
		"4: LDR v9.8, [v0+0].8",
		"4: ADD v10.8, v9.8, $15",
		"4: AND v10.8, v10.8, $-16",
		"4: LDR v11.8, [v10+0].8",
		"4: STR v11.8, [v1+0].8",
		"4: LDR v11.8, [v10+8].8",
		"4: STR v11.8, [v1+8].8",
		"4: ADD v12.8, v10.8, $16",
		"4: STR v12.8, [v0+0].8",
		"4: B b5",
		"5: RET mask=0",
		NULL
	};
	static const char *const quad_ir[] = {
		"func $h global (i64 v1, ...) -> void {",
		"b0:",
		"  v2 = vaarg.f128 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const quad_expected[] = {
		"0: STR %x0.8, [s1+0].8",
		"0: STR %x1.8, [s1+8].8",
		"0: STR %x2.8, [s1+16].8",
		"0: STR %x3.8, [s1+24].8",
		"0: STR %x4.8, [s1+32].8",
		"0: STR %x5.8, [s1+40].8",
		"0: STR %x6.8, [s1+48].8",
		"0: STR %x7.8, [s1+56].8",
		"0: STR_FP %v0.16, [s2+0].16",
		"0: STR_FP %v1.16, [s2+16].16",
		"0: STR_FP %v2.16, [s2+32].16",
		"0: STR_FP %v3.16, [s2+48].16",
		"0: STR_FP %v4.16, [s2+64].16",
		"0: STR_FP %v5.16, [s2+80].16",
		"0: STR_FP %v6.16, [s2+96].16",
		"0: STR_FP %v7.16, [s2+112].16",
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v1.4, [v0+28].4",
		"1: CMP v1.4, $0",
		"1: BCOND ge, b4",
		"1: B b2",
		"2: ADD v2.4, v1.4, $16",
		"2: STR v2.4, [v0+28].4",
		"2: CMP v2.4, $0",
		"2: BCOND gt, b4",
		"2: B b3",
		"3: LDR v3.8, [v0+16].8",
		"3: SXTW v4.8, v1.4",
		"3: ADD v5.8, v3.8, v4.8",
		"3: LDR v6.8, [v5+0].8",
		"3: STR v6.8, [s0+0].8",
		"3: LDR v6.8, [v5+8].8",
		"3: STR v6.8, [s0+8].8",
		"3: B b5",
		"4: LDR v7.8, [v0+0].8",
		"4: ADD v8.8, v7.8, $15",
		"4: AND v8.8, v8.8, $-16",
		"4: LDR v9.8, [v8+0].8",
		"4: STR v9.8, [s0+0].8",
		"4: LDR v9.8, [v8+8].8",
		"4: STR v9.8, [s0+8].8",
		"4: ADD v10.8, v8.8, $16",
		"4: STR v10.8, [v0+0].8",
		"4: B b5",
		"5: RET mask=0",
		NULL
	};
	static const char *const double_ir[] = {
		"func $d global (i64 v1, ...) -> void {",
		"b0:",
		"  v2 = vaarg.f64 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: STR %x0.8, [s0+0].8",
		"0: STR %x1.8, [s0+8].8",
		"0: STR %x2.8, [s0+16].8",
		"0: STR %x3.8, [s0+24].8",
		"0: STR %x4.8, [s0+32].8",
		"0: STR %x5.8, [s0+40].8",
		"0: STR %x6.8, [s0+48].8",
		"0: STR %x7.8, [s0+56].8",
		"0: STR_FP %v0.16, [s1+0].16",
		"0: STR_FP %v1.16, [s1+16].16",
		"0: STR_FP %v2.16, [s1+32].16",
		"0: STR_FP %v3.16, [s1+48].16",
		"0: STR_FP %v4.16, [s1+64].16",
		"0: STR_FP %v5.16, [s1+80].16",
		"0: STR_FP %v6.16, [s1+96].16",
		"0: STR_FP %v7.16, [s1+112].16",
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v2.4, [v0+28].4",
		"1: CMP v2.4, $0",
		"1: BCOND ge, b4",
		"1: B b2",
		"2: ADD v3.4, v2.4, $16",
		"2: STR v3.4, [v0+28].4",
		"2: CMP v3.4, $0",
		"2: BCOND gt, b4",
		"2: B b3",
		"3: LDR v4.8, [v0+16].8",
		"3: SXTW v5.8, v2.4",
		"3: ADD v6.8, v4.8, v5.8",
		"3: LDR_FP v1.8, [v6+0].8",
		"3: B b5",
		"4: LDR v7.8, [v0+0].8",
		"4: LDR_FP v1.8, [v7+0].8",
		"4: ADD v8.8, v7.8, $8",
		"4: STR v8.8, [v0+0].8",
		"4: B b5",
		"5: RET mask=0",
		NULL
	};
	struct fixture fx;

	/* A 24-byte aggregate is passed as a pointer, so one 8-byte step is taken and the object is copied through the pointer. */
	expect_function("indirect aggregate", indirect_ir, "f", indirect_expected);

	/* 16-byte alignment rounds the register offset up by 15 and clears the low four bits, and rounds the stack position the same way. */
	expect_function("aligned aggregate", aligned_ir, "g", aligned_expected);

	/* A long double is 16 bytes in the V save area and 16-aligned on the stack. */
	expect_function("long double", quad_ir, "h", quad_expected);

	/* A double is 8 bytes of a 16-byte entry of the V save area, and 8 on the stack. */
	expect_function("double", double_ir, "d", double_expected);

	/* The variadic save areas are 64 and 128 bytes, 16-aligned, and the marker of the stacked arguments has no size. */
	fixture_parse(&fx, indirect_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		check_slot(&fx.func, 0, 64, 16);
		check_slot(&fx.func, 1, 128, 16);
		check_slot(&fx.func, 2, 0, 16);
	}

	fixture_close(&fx);
}

/* Checks lower vastart zero offsets: when the named arguments use every register of both save areas the offsets are zero and come from the zero register. */
static void
test_a64_lower_vastart_zero_offsets(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, f64 v9, f64 v10, f64 v11, f64 v12, f64 v13, f64 v14, f64 v15, f64 v16, ...) -> void {",
		"b0:",
		"  vastart [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STR %x0.8, [s0+0].8",
		"0: STR %x1.8, [s0+8].8",
		"0: STR %x2.8, [s0+16].8",
		"0: STR %x3.8, [s0+24].8",
		"0: STR %x4.8, [s0+32].8",
		"0: STR %x5.8, [s0+40].8",
		"0: STR %x6.8, [s0+48].8",
		"0: STR %x7.8, [s0+56].8",
		"0: STR_FP %v0.16, [s1+0].16",
		"0: STR_FP %v1.16, [s1+16].16",
		"0: STR_FP %v2.16, [s1+32].16",
		"0: STR_FP %v3.16, [s1+48].16",
		"0: STR_FP %v4.16, [s1+64].16",
		"0: STR_FP %v5.16, [s1+80].16",
		"0: STR_FP %v6.16, [s1+96].16",
		"0: STR_FP %v7.16, [s1+112].16",
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: MOV v2.8, %x2.8",
		"0: MOV v3.8, %x3.8",
		"0: MOV v4.8, %x4.8",
		"0: MOV v5.8, %x5.8",
		"0: MOV v6.8, %x6.8",
		"0: MOV v7.8, %x7.8",
		"0: FMOV v8.8, %v0.8",
		"0: FMOV v9.8, %v1.8",
		"0: FMOV v10.8, %v2.8",
		"0: FMOV v11.8, %v3.8",
		"0: FMOV v12.8, %v4.8",
		"0: FMOV v13.8, %v5.8",
		"0: FMOV v14.8, %v6.8",
		"0: FMOV v15.8, %v7.8",
		"0: B b1",
		"1: ADD v16.8, [s2+0].8",
		"1: STR v16.8, [v0+0].8",
		"1: ADD v17.8, [s0+64].8",
		"1: STR v17.8, [v0+8].8",
		"1: ADD v18.8, [s1+128].8",
		"1: STR v18.8, [v0+16].8",
		"1: STR %xzr.4, [v0+24].4",
		"1: STR %xzr.4, [v0+28].4",
		"1: RET mask=0",
		NULL
	};

	/* All eight x and all eight V registers are named, so nothing is left in the save areas and nothing is stacked. */
	expect_function("zero offsets", ir, "f", expected);
}

/* Checks lower stacked floats and pointers: floating-point and long double parameters past v7, and a large aggregate whose pointer is the ninth argument. */
static void
test_a64_lower_stacked_floats_and_pointers(void)
{
	static const char *const double_ir[] = {
		"func $f global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9) -> f64 {",
		"b0:",
		"  ret v9",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: FMOV v0.8, %v0.8",
		"0: FMOV v1.8, %v1.8",
		"0: FMOV v2.8, %v2.8",
		"0: FMOV v3.8, %v3.8",
		"0: FMOV v4.8, %v4.8",
		"0: FMOV v5.8, %v5.8",
		"0: FMOV v6.8, %v6.8",
		"0: FMOV v7.8, %v7.8",
		"0: LDR_FP v8.8, [s0+0].8",
		"0: B b1",
		"1: FMOV %v0.8, v8.8",
		"1: RET mask=16",
		NULL
	};
	static const char *const quad_ir[] = {
		"func $g global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f128 v9) -> void {",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const quad_expected[] = {
		"0: FMOV v0.8, %v0.8",
		"0: FMOV v1.8, %v1.8",
		"0: FMOV v2.8, %v2.8",
		"0: FMOV v3.8, %v3.8",
		"0: FMOV v4.8, %v4.8",
		"0: FMOV v5.8, %v5.8",
		"0: FMOV v6.8, %v6.8",
		"0: FMOV v7.8, %v7.8",
		"0: LDR v8.8, [s1+0].8",
		"0: STR v8.8, [s0+0].8",
		"0: LDR v8.8, [s1+8].8",
		"0: STR v8.8, [s0+8].8",
		"0: B b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const pointer_ir[] = {
		"agg A0 size 24 align 8",
		"declare func $g",
		"func $h global (i64 v1) -> void {",
		"b0:",
		"  call.void $g(i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const pointer_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v1.8, [v0+0].8",
		"1: STR v1.8, [s0+0].8",
		"1: LDR v1.8, [v0+8].8",
		"1: STR v1.8, [s0+8].8",
		"1: LDR v1.8, [v0+16].8",
		"1: STR v1.8, [s0+16].8",
		"1: ADD v2.8, [s0+0].8",
		"1: STR v2.8, [%sp+0].8",
		"1: MOV %x0.8, v0.8",
		"1: MOV %x1.8, v0.8",
		"1: MOV %x2.8, v0.8",
		"1: MOV %x3.8, v0.8",
		"1: MOV %x4.8, v0.8",
		"1: MOV %x5.8, v0.8",
		"1: MOV %x6.8, v0.8",
		"1: MOV %x7.8, v0.8",
		"1: BL $g call, {gpr=255 fpr=0 x8=0 stack=16}",
		"1: RET mask=0",
		NULL
	};

	/* The ninth double is the first stacked argument, and a long double after eight doubles is copied from the stack into its slot. */
	expect_function("stacked double", double_ir, "f", double_expected);
	expect_function("stacked long double", quad_ir, "g", quad_expected);

	/* With all eight x registers taken, the address of the copy of a large aggregate is stored at the stack pointer. */
	expect_function("pointer on the stack", pointer_ir, "h", pointer_expected);
}

/* Checks lower constant shapes: constants whose sign or width decides the form, constants on the left of a product and a mask, and a 16-bit switch compared in a chain. */
static void
test_a64_lower_constant_shapes(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i32 v2, i64 v3, i16 v4) -> i32 {",
		"b0:",
		"  v5 = icmp.slt.i8 v1, 100",
		"  v6 = icmp.ult.i8 v1, 200",
		"  v7 = add.i32 v2, 0x40000000",
		"  v8 = mul.i64 3, v3",
		"  v9 = and.i64 0xff, v3",
		"  switch.i16 v4 [3: b1, 40000: b2] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		"object $i size 8 align 8 global internal zero",
		"func $g global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $i",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.8, %x2.8",
		"0: MOV v3.4, %x3.4",
		"0: B b1",
		"1: SXTB v9.4, v0.4",
		"1: CMP v9.4, $100",
		"1: CSET v4.4, lt",
		"1: UXTB v10.4, v0.4",
		"1: CMP v10.4, $200",
		"1: CSET v5.4, lo",
		"1: MOVZ v11.4, $16384, $16",
		"1: ADD v6.4, v1.4, v11.4",
		"1: MOVZ v12.8, $3, $0",
		"1: MUL v7.8, v2.8, v12.8",
		"1: AND v8.8, v2.8, $255",
		"1: UXTH v13.4, v3.4",
		"1: CMP v13.4, $3",
		"1: BCOND eq, b2",
		"1: B b5",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $2, $0",
		"3: RET mask=1",
		"4: MOVZ %x0.4, $3, $0",
		"4: RET mask=1",
		"5: MOVZ v14.4, $40000, $0",
		"5: CMP v13.4, v14.4",
		"5: BCOND eq, b3",
		"5: B b4",
		NULL
	};
	static const char *const internal_expected[] = {
		"0: B b1",
		"1: ADRP v0.8, $i pcrel",
		"1: ADD_LO12 v0.8, v0.8, $i pcrel",
		"1: MOV %x0.8, v0.8",
		"1: RET mask=1",
		NULL
	};

	/* 100 and 200 are compared as the sign or the zero extension makes them; 0x40000000 has only a high chunk and a sign bit that is not the top of 8 bits; 3 and 0xff sit on the left of a product and a mask. */
	expect_function("constants", ir, "f", expected);

	/* A definition with internal visibility cannot be replaced either. */
	expect_function("internal symbol", ir, "g", internal_expected);
}

/* Checks lower copy pieces: the edge of the inline copy, and pieces that are exactly 4 and 2 bytes. */
static void
test_a64_lower_copy_pieces(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 128 align 8",
		"  memcpy [v1], [v2] size 12 align 4",
		"  memcpy [v1], [v2] size 10 align 2",
		"  ret",
		"}",
		NULL
	};
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	unsigned offset;

	/* 128 bytes are 16 words, 12 bytes a word and a word of 4, 10 bytes a word and one of 2. */
	zc_buf_init(&expected);
	zc_buf_puts(&expected, "0: MOV v0.8, %x0.8\n0: MOV v1.8, %x1.8\n0: B b1\n");
	for (offset = 0;
	     offset < 128;
	     offset += 8) {
		zc_buf_printf(&expected, "1: LDR v2.8, [v1+%u].8\n", offset);
		zc_buf_printf(&expected, "1: STR v2.8, [v0+%u].8\n", offset);
	}

	zc_buf_puts(&expected, "1: LDR v3.8, [v1+0].8\n1: STR v3.8, [v0+0].8\n1: LDR v3.4, [v1+8].4\n1: STR v3.4, [v0+8].4\n");
	zc_buf_puts(&expected, "1: LDR v4.8, [v1+0].8\n1: STR v4.8, [v0+0].8\n1: LDR v4.4, [v1+8].2\n1: STR v4.4, [v0+8].2\n");
	zc_buf_puts(&expected, "1: RET mask=0\n");
	zc_buf_putc(&expected, 0);

	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.func);
		compare_text("copy pieces", (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
	}

	fixture_close(&fx);
	zc_buf_free(&expected);
}

/* Counts the instructions of one opcode in a machine function. */
static unsigned
count_opcode(
	const struct cg_func *func,
	uint32_t opcode)
{
	const struct cg_block *block;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned count;

	/* Looks at every instruction of every block. */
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

	return count;
}

/* Lowers a switch of cases at multiples of 3 up to a last case, and returns the machine function in the fixture. */
static void
lower_big_switch(
	struct fixture *fx,
	unsigned regular_count,
	unsigned last_case)
{
	struct zc_buf text;
	unsigned number;

	/* The text of a function that switches on the cases 0, 3, 6 ... and the last case. */
	zc_buf_init(&text);
	zc_buf_puts(&text, "func $f global (i32 v1) -> i32 {\nb0:\n  switch.i32 v1 [");
	for (number = 0;
	     number < regular_count;
	     number++)
		zc_buf_printf(&text, "%u: b1, ", 3 * number);

	zc_buf_printf(&text, "%u: b1] default b2\nb1:\n  ret 1\nb2:\n  ret 2\n}\n", last_case);
	fixture_parse_text(fx, (const char *)text.data, text.length);
	zc_buf_free(&text);
	if (fx->parsed)
		fixture_lower(fx, "f");
}

/* Checks lower switch limits: a table may span 65535 values from the first case to the last and no more, even when the cases are dense enough. */
static void
test_a64_lower_switch_limits(void)
{
	struct fixture fx;

	/* 21846 cases up to 65535: a span of 65535, the largest table. */
	lower_big_switch(&fx, 21845, 65535);
	if (fx.lowered) {
		CHECK_U64(count_opcode(&fx.func, A64_JMP_TABLE), 1);
		CHECK_U64(count_opcode(&fx.func, A64_JT_TARGET), 65536);
		CHECK_U64(count_opcode(&fx.func, A64_BCOND), 1);
	}

	fixture_close(&fx);

	/* The same number of cases with the last at 65536: a span of 65536, one too many, so every case is compared. */
	lower_big_switch(&fx, 21845, 65536);
	if (fx.lowered) {
		CHECK_U64(count_opcode(&fx.func, A64_JMP_TABLE), 0);
		CHECK_U64(count_opcode(&fx.func, A64_BCOND), 21846);
	}

	fixture_close(&fx);

	/* A span that an immediate cannot hold is compared from a register of 64 bits. */
	lower_big_switch(&fx, 1400, 4200);
	if (fx.lowered) {
		CHECK_U64(count_opcode(&fx.func, A64_JMP_TABLE), 1);
		CHECK_U64(cg_inst_at(cg_block_at(&fx.func, 1), 1)->opcode, A64_MOVZ);
		CHECK_U64(cg_inst_at(cg_block_at(&fx.func, 1), 1)->op[0].size, 8);
		CHECK_U64(cg_inst_at(cg_block_at(&fx.func, 1), 2)->op[1].kind, CG_OPD_REG);
		CHECK_U64(cg_inst_at(cg_block_at(&fx.func, 1), 2)->op[1].size, 8);
		CHECK_U64(cg_inst_at(cg_block_at(&fx.func, 1), 2)->op[0].size, 8);
	}

	fixture_close(&fx);
}

/* Checks lower address shapes: a displacement at the edge of the unscaled form, a symbol that is protected, and the address of a global used once as a base. */
static void
test_a64_lower_address_shapes(void)
{
	static const char *const edge_ir[] = {
		"func $g global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = load.i32 [v1+255] align 1",
		"  v3 = load.i32 [v1+256] align 4",
		"  v4 = load.i32 [v1-256] align 4",
		"  v5 = load.i32 [v1-257] align 1",
		"  v6 = load.i32 [v1+100000] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const edge_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v1.4, [v0+255].4",
		"1: LDR v2.4, [v0+256].4",
		"1: LDR v3.4, [v0-256].4",
		"1: SUB v6.8, v0.8, $257",
		"1: LDR v4.4, [v6+0].4",
		"1: MOVZ v8.8, $34464, $0",
		"1: MOVK v8.8, $1, $16",
		"1: ADD v7.8, v0.8, v8.8",
		"1: LDR v5.4, [v7+0].4",
		"1: MOV %x0.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const symbol_ir[] = {
		"object $p size 8 align 8 global protected zero",
		"object $d size 8 align 8 global zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $p",
		"  v2 = load.i64 [v1+0] align 8",
		"  v3 = globaladdr $d",
		"  store.i64 [v3+8], $p+16 align 8",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const symbol_expected[] = {
		"0: B b1",
		"1: ADRP v0.8, $p pcrel",
		"1: ADD_LO12 v0.8, v0.8, $p pcrel",
		"1: LDR v1.8, [v0+0].8",
		"1: ADRP v2.8, $d got",
		"1: LDR_GOT v2.8, v2.8, $d got",
		"1: ADRP v3.8, $p+16 pcrel",
		"1: ADD_LO12 v3.8, v3.8, $p+16 pcrel",
		"1: STR v3.8, [v2+8].8",
		"1: MOV %x0.8, v1.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const fold_ir[] = {
		"func $k global (i32 v1) -> i64 {",
		"  slot s0 size 16 align 4 local",
		"  slot s1 size 16 align 4 local",
		"b0:",
		"  v2 = slotaddr s0",
		"  store.i32 [v2+4], v1 align 4",
		"  v3 = slotaddr s1",
		"  v4 = add.i64 v3, 8",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const fold_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: STR v0.4, [s0+4].4",
		"1: ADD v2.8, [s1+0].8",
		"1: ADD v3.8, v2.8, $8",
		"1: MOV %x0.8, v3.8",
		"1: RET mask=1",
		NULL
	};

	static const char *const twice_ir[] = {
		"func $m global () -> i32 {",
		"  slot s0 size 16 align 4 local",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = load.i32 [v1+0] align 4",
		"  v3 = load.i32 [v1+4] align 4",
		"  v4 = add.i32 v2, v3",
		"  ret v4",
		"}",
		"func $n global () -> i32 {",
		"  slot s0 size 16 align 4 local",
		"  slot s1 size 16 align 4 local",
		"b0:",
		"  v1 = slotaddr s0",
		"  v1 = slotaddr s1",
		"  v2 = load.i32 [v1+0] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const twice_m_expected[] = {
		"0: B b1",
		"1: ADD v0.8, [s0+0].8",
		"1: LDR v1.4, [v0+0].4",
		"1: LDR v2.4, [v0+4].4",
		"1: ADD v3.4, v1.4, v2.4",
		"1: MOV %x0.4, v3.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const twice_n_expected[] = {
		"0: B b1",
		"1: ADD v0.8, [s0+0].8",
		"1: ADD v0.8, [s1+0].8",
		"1: LDR v1.4, [v0+0].4",
		"1: MOV %x0.4, v1.4",
		"1: RET mask=1",
		NULL
	};

	/* 255 is the last byte offset of the unscaled form and 256 is a whole word offset the scaled form holds; -256 fits and -257 does not. */
	expect_function("unscaled edge", edge_ir, "g", edge_expected);

	/* A protected definition cannot be interposed, so it is reached from the program counter; an exported one through the GOT; an address made by globaladdr stays in a register even when only a load uses it. */
	expect_function("symbols", symbol_ir, "f", symbol_expected);

	/* A slot address used once by a store is folded into it; one used by anything else is made in a register. */
	expect_function("folding", fold_ir, "k", fold_expected);

	/* One used twice, or one defined twice, is not folded. */
	expect_function("used twice", twice_ir, "m", twice_m_expected);
	expect_function("defined twice", twice_ir, "n", twice_n_expected);
}

/* Checks lower narrow shapes: the other signed conditions on 8 and 16 bits, an unsigned one with a constant, signed constants in 16-bit divisions, and logical immediates at the width of the operand. */
static void
test_a64_lower_narrow_shapes(void)
{
	static const char *const compare_ir[] = {
		"func $f global (i8 v1, i16 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.sle.i8 v1, 5",
		"  v4 = icmp.sgt.i16 v2, -7",
		"  v5 = icmp.sge.i8 v1, v1",
		"  v6 = icmp.ule.i16 v2, 300",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const compare_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: SXTB v6.4, v0.4",
		"1: CMP v6.4, $5",
		"1: CSET v2.4, le",
		"1: SXTH v7.4, v1.4",
		"1: CMP v7.4, $-7",
		"1: CSET v3.4, gt",
		"1: SXTB v8.4, v0.4",
		"1: SXTB v9.4, v0.4",
		"1: CMP v8.4, v9.4",
		"1: CSET v4.4, ge",
		"1: UXTH v10.4, v1.4",
		"1: CMP v10.4, $300",
		"1: CSET v5.4, ls",
		"1: MOV %x0.4, v2.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const divide_ir[] = {
		"func $f global (i16 v1) -> i16 {",
		"b0:",
		"  v2 = sdiv.i16 v1, -3",
		"  v3 = urem.i16 v1, 65535",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const divide_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: SXTH v3.4, v0.4",
		"1: MOVN v4.4, $2, $0",
		"1: SDIV v1.4, v3.4, v4.4",
		"1: UXTH v5.4, v0.4",
		"1: MOVZ v6.4, $65535, $0",
		"1: UDIV v7.4, v5.4, v6.4",
		"1: MUL v8.4, v7.4, v6.4",
		"1: SUB v2.4, v5.4, v8.4",
		"1: MOV %x0.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const logical_ir[] = {
		"func $f global (i64 v1, i32 v2) -> i64 {",
		"b0:",
		"  v3 = and.i64 v1, 0x1000000ff",
		"  v4 = and.i32 v2, 0x80000001",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const logical_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: MOVZ v4.8, $255, $0",
		"1: MOVK v4.8, $1, $32",
		"1: AND v2.8, v0.8, v4.8",
		"1: AND v3.4, v1.4, $2147483649",
		"1: MOV %x0.8, v2.8",
		"1: RET mask=1",
		NULL
	};

	/* le, gt, ge and ls: the signed ones sign-extend to 32 bits, the unsigned one zero-extends; -7 and 300 are compared as the extension sees them. */
	expect_function("narrow compares", compare_ir, "f", compare_expected);

	/* -3 in 16 bits is 0xfffffffd after the sign extension (MOVN), 65535 is itself after a zero extension. */
	expect_function("16-bit divides", divide_ir, "f", divide_expected);

	/* 0x1000000ff is two runs in 64 bits though its low word is one; 0x80000001 is one rotated run in 32 bits though it is not in 64. */
	expect_function("logical widths", logical_ir, "f", logical_expected);
}

/* Checks uses per class limit: no instruction of any lowered function reads more than two virtual registers of one class, and the counter does see three. */
static void
test_a64_uses_per_class_limit(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i32 v3, i32 v4) -> i64 {",
		"b0:",
		"  v5 = srem.i32 v3, v4",
		"  v6 = load.i64 [v1+8] align 8",
		"  store.i64 [v2+16], v6 align 8",
		"  memcpy [v1], [v2] size 40 align 8",
		"  v7 = icmp.slt.i32 v3, v4",
		"  cbr v7, b1, b2",
		"b1:",
		"  v8 = add.i64 v6, v1",
		"  ret v8",
		"b2:",
		"  switch.i32 v3 [1: b1, 2: b1, 3: b1, 4: b2] default b1",
		"}",
		NULL
	};
	struct fixture fx;
	struct cg_func counter_func;
	struct zc_arena counter_arena;
	struct cg_inst counter_inst;
	cg_reg first;
	cg_reg second;
	cg_reg third;
	unsigned saved;

	/* A function mixing three-operand operations, memory with a base, a copy, a compare and a switch. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	fixture_close(&fx);

	/* Nothing lowered so far reads three registers of one class, but something reads two. */
	CHECK_U64(most_uses_in_one_class, 2);

	/* An instruction made by hand that reads three is seen as three: the counter above is not blind. */
	saved = most_uses_in_one_class;
	most_uses_in_one_class = 0;
	zc_arena_init(&counter_arena, 0);
	cg_func_init(&counter_func, &counter_arena, "counter");
	first = cg_vreg_new(&counter_func, A64_CLASS_GPR);
	second = cg_vreg_new(&counter_func, A64_CLASS_GPR);
	third = cg_vreg_new(&counter_func, A64_CLASS_GPR);
	memset(&counter_inst, 0, sizeof(counter_inst));
	counter_inst.opcode = A64_ADD;
	counter_inst.operand_count = 3;
	counter_inst.op[0] = cg_opd_reg(first, 8);
	counter_inst.op[1] = cg_opd_reg(second, 8);
	counter_inst.op[2] = cg_opd_reg(third, 8);
	note_register_reads(&counter_func, &counter_inst);
	CHECK_U64(most_uses_in_one_class, 2);

	/* A store of a value through a base and an index reads three. */
	memset(&counter_inst, 0, sizeof(counter_inst));
	counter_inst.opcode = A64_STR;
	counter_inst.operand_count = 2;
	counter_inst.op[0] = cg_opd_reg(first, 8);
	counter_inst.op[1] = cg_opd_mem(second, third, 1, 0, 8);
	note_register_reads(&counter_func, &counter_inst);
	CHECK_U64(most_uses_in_one_class, 3);
	most_uses_in_one_class = saved;

	cg_func_free(&counter_func);
	zc_arena_free(&counter_arena);
}

/* One expected description of an instruction shape: the operand kinds written R (x register), W (w register), I (immediate), M (memory), S (symbol) and B (block), the flag of each of the first three operands, the terminator and copy marks. */
struct info_row {
	uint32_t opcode;
	const char *shape;
	unsigned flags0;
	unsigned flags1;
	unsigned flags2;
	int terminator;
	int copy;
};

/* The rows: the uses and definitions of each opcode as the instruction table lists them (a register operand is a use, a definition, or both, and a memory operand's base is always a use). */
static const struct info_row info_rows[] = {
	{ A64_MOV, "RR", CG_DEF, CG_USE, 0, 0, 1 },
	{ A64_MOV, "WW", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_MOVZ, "RII", CG_DEF, 0, 0, 0, 0 },
	{ A64_MOVN, "RII", CG_DEF, 0, 0, 0, 0 },
	{ A64_MOVK, "RII", CG_USE | CG_DEF, 0, 0, 0, 0 },
	{ A64_ORR_IMM_ZR, "RI", CG_DEF, 0, 0, 0, 0 },
	{ A64_ADD, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_ADD, "RRI", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_ADD, "RM", CG_DEF, 0, 0, 0, 0 },
	{ A64_SUB, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_AND, "RRI", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_ORR, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_EOR, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_MVN, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_NEG, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_MUL, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_UMULH, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_SMULH, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_ROR, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_SDIV, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_UDIV, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_LSL, "RRI", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_LSR, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_ASR, "RRI", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_SXTB, "RW", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_SXTH, "RW", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_SXTW, "RW", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_UXTB, "WW", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_UXTH, "WW", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_UXTW, "RW", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_CMP, "RR", CG_USE, CG_USE, 0, 0, 0 },
	{ A64_CMP, "RI", CG_USE, 0, 0, 0, 0 },
	{ A64_CSET, "WI", CG_DEF, 0, 0, 0, 0 },
	{ A64_REV16, "WW", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_REV, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_ADRP, "RS", CG_DEF, 0, 0, 0, 0 },
	{ A64_ADD_LO12, "RRS", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_LDR_GOT, "RRS", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_LDR, "RM", CG_DEF, 0, 0, 0, 0 },
	{ A64_STR, "RM", CG_USE, 0, 0, 0, 0 },
	{ A64_LDR_FP, "RM", CG_DEF, 0, 0, 0, 0 },
	{ A64_STR_FP, "RM", CG_USE, 0, 0, 0, 0 },
	{ A64_LDP, "RRM", CG_DEF, CG_DEF, 0, 0, 0 },
	{ A64_STP, "RRM", CG_USE, CG_USE, 0, 0, 0 },
	{ A64_B, "B", 0, 0, 0, 1, 0 },
	{ A64_BCOND, "IB", 0, 0, 0, 1, 0 },
	{ A64_CBZ, "WB", CG_USE, 0, 0, 1, 0 },
	{ A64_CBNZ, "WB", CG_USE, 0, 0, 1, 0 },
	{ A64_TBZ, "WIB", CG_USE, 0, 0, 1, 0 },
	{ A64_TBNZ, "WIB", CG_USE, 0, 0, 1, 0 },
	{ A64_JMP_TABLE, "RI", CG_USE, 0, 0, 1, 0 },
	{ A64_JT_TARGET, "B", 0, 0, 0, 1, 0 },
	{ A64_SUB_SP, "R", CG_USE, 0, 0, 0, 0 },
	{ A64_ALLOCA_ADDR, "R", CG_DEF, 0, 0, 0, 0 },
	{ A64_MOV_FROM_SP, "R", CG_DEF, 0, 0, 0, 0 },
	{ A64_MOV_TO_SP, "R", CG_USE, 0, 0, 0, 0 },
	{ A64_FMOV, "RR", CG_DEF, CG_USE, 0, 0, 1 },
	{ A64_FMOV_TO_GPR, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_FMOV_FROM_GPR, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_FMOV_ZERO, "R", CG_DEF, 0, 0, 0, 0 },
	{ A64_FADD, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_FSUB, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_FMUL, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_FDIV, "RRR", CG_DEF, CG_USE, CG_USE, 0, 0 },
	{ A64_FNEG, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_FCMP, "RR", CG_USE, CG_USE, 0, 0, 0 },
	{ A64_SCVTF, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_UCVTF, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_FCVTZS, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_FCVTZU, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_FCVT, "RR", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_LDAR, "RM", CG_DEF, 0, 0, 0, 0 },
	{ A64_STLR, "RM", CG_USE, 0, 0, 0, 0 },
	{ A64_DMB, "I", 0, 0, 0, 0, 0 },
	{ A64_MRS_TP, "R", CG_DEF, 0, 0, 0, 0 },
	{ A64_TLS_LE, "RRS", CG_DEF, CG_USE, 0, 0, 0 },
	{ A64_TLS_IE, "RS", CG_DEF, 0, 0, 0, 0 },
	{ A64_TRAP, "", 0, 0, 0, 0, 0 }
};

/* Asks the target about an instruction, the way the code generator does. */
static void
ask_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	unsigned position;

	/* The code generator starts from no flags, no ties and no fixed registers. */
	memset(info, 0, sizeof(*info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info->tied[position] = -1;

	a64_operand_info(inst, info);
}

/* Builds an instruction of the shape a row names, with a different virtual register in every register operand. */
static void
build_instruction(
	struct cg_inst *inst,
	const struct info_row *row)
{
	unsigned position;
	char kind;

	memset(inst, 0, sizeof(*inst));
	inst->opcode = row->opcode;
	inst->operand_count = (unsigned)strlen(row->shape);
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		kind = row->shape[position];
		if (kind == 'R')
			inst->op[position] = cg_opd_reg(CG_VREG_BASE + position, 8);
		else if (kind == 'W')
			inst->op[position] = cg_opd_reg(CG_VREG_BASE + position, 4);
		else if (kind == 'I')
			inst->op[position] = cg_opd_imm(0, 4);
		else if (kind == 'M')
			inst->op[position] = cg_opd_mem(CG_VREG_BASE + 9, CG_REG_NONE, 1, 0, 8);
		else if (kind == 'S')
			inst->op[position] = cg_opd_sym(1, 0, CG_REF_PCREL);
		else
			inst->op[position] = cg_opd_block(1);
	}
}

/* Returns the number of registers in a terminated list. */
static unsigned
list_length(
	const cg_reg *list)
{
	unsigned length;

	/* A missing list is empty. */
	if (list == NULL)
		return 0;

	/* Counts up to the terminator. */
	length = 0;
	while (list[length] != CG_REG_NONE)
		length++;

	return length;
}

/* Tells whether a terminated list holds a register. */
static int
list_has(
	const cg_reg *list,
	cg_reg reg)
{
	unsigned number;

	/* A missing list holds nothing. */
	if (list == NULL)
		return 0;

	/* Looks at each entry. */
	for (number = 0;
	     list[number] != CG_REG_NONE;
	     number++) {
		if (list[number] == reg)
			return 1;
	}

	return 0;
}

/* Checks class tables: the two register classes, their allocation order, scratch registers and callee-saved sets, as the calling convention names them. */
static void
test_a64_class_tables(void)
{
	const struct cg_reg_class *general;
	const struct cg_reg_class *vector;
	unsigned count;
	uint64_t expected_general;
	uint64_t expected_vector;
	unsigned number;

	CHECK_U64(a64_cg_target_ops.class_count, 2);
	general = &a64_cg_target_ops.classes[A64_CLASS_GPR];
	vector = &a64_cg_target_ops.classes[A64_CLASS_FPR];
	CHECK_STR(general->name, "gpr");
	CHECK_STR(vector->name, "fpr");
	CHECK_U64(general->spill_size, 8);
	CHECK_U64(vector->spill_size, 8);

	/* x9 to x14, x0 to x8, x19 to x28 in this order; never x15 to x18, x29 and x30. */
	CHECK_U64(list_length(general->allocatable), 25);
	CHECK_U64(general->allocatable[0], A64_X9);
	CHECK_U64(general->allocatable[5], A64_X14);
	CHECK_U64(general->allocatable[6], A64_X0);
	CHECK_U64(general->allocatable[14], A64_X8);
	CHECK_U64(general->allocatable[15], A64_X19);
	CHECK_U64(general->allocatable[24], A64_X28);
	CHECK_U64(list_length(general->scratch), 2);
	CHECK_U64(general->scratch[0], A64_X16);
	CHECK_U64(general->scratch[1], A64_X17);
	CHECK(!list_has(general->allocatable, A64_X15));
	CHECK(!list_has(general->allocatable, A64_X16));
	CHECK(!list_has(general->allocatable, A64_X17));

	/* v16 to v29, v0 to v7, v8 to v15; v30 and v31 are the scratch pair. */
	CHECK_U64(list_length(vector->allocatable), 30);
	CHECK_U64(vector->allocatable[0], A64_V16);
	CHECK_U64(vector->allocatable[13], A64_V29);
	CHECK_U64(vector->allocatable[14], A64_V0);
	CHECK_U64(vector->allocatable[22], A64_V8);
	CHECK_U64(vector->allocatable[29], A64_V15);
	CHECK_U64(list_length(vector->scratch), 2);
	CHECK_U64(vector->scratch[0], A64_V30);
	CHECK_U64(vector->scratch[1], A64_V31);

	/* Callee-saved: x19 to x28 and the low halves of v8 to v15. */
	expected_general = 0;
	for (number = A64_X19;
	     number <= A64_X28;
	     number++)
		expected_general |= (uint64_t)1 << number;

	expected_vector = 0;
	for (number = A64_V8;
	     number <= A64_V15;
	     number++)
		expected_vector |= (uint64_t)1 << number;

	CHECK(general->callee_saved == expected_general);
	CHECK(vector->callee_saved == expected_vector);
	count = 0;
	CHECK_U64(count, 0);
}

/* Checks operand info every opcode: the flags of each opcode's operands, the terminator and copy marks, and the call and return lists. */
static void
test_a64_operand_info_every_opcode(void)
{
	struct cg_operand_info info;
	struct cg_inst inst;
	struct info_row call_row;
	struct cg_asm description;
	unsigned char described[A64_OP_LIMIT];
	unsigned number;
	unsigned opcode;

	memset(described, 0, sizeof(described));

	/* Every row: the three flags, the marks, and no implicit registers or clobbers. */
	for (number = 0;
	     number < sizeof(info_rows) / sizeof(info_rows[0]);
	     number++) {
		build_instruction(&inst, &info_rows[number]);
		ask_operand_info(&inst, &info);
		CHECK_U64(info.flags[0], info_rows[number].flags0);
		CHECK_U64(info.flags[1], info_rows[number].flags1);
		CHECK_U64(info.flags[2], info_rows[number].flags2);
		CHECK_I64(info.is_terminator, info_rows[number].terminator);
		CHECK_I64(info.is_copy, info_rows[number].copy);
		CHECK_I64(info.is_call, 0);
		CHECK_U64(list_length(info.implicit_uses), 0);
		CHECK_U64(list_length(info.implicit_defs), 0);
		CHECK_U64(list_length(info.clobbers), 0);
		described[info_rows[number].opcode] = 1;
	}

	/* A move of one register to another at a different size is no copy. */
	call_row.opcode = A64_FMOV;
	call_row.shape = "RR";
	build_instruction(&inst, &call_row);
	inst.op[0].size = 4;
	ask_operand_info(&inst, &info);
	CHECK_I64(info.is_copy, 0);

	/* A call: reads the argument registers its mask names, writes the result registers, destroys the caller-saved ones; a register callee is a use. */
	call_row.opcode = A64_BL;
	call_row.shape = "SI";
	build_instruction(&inst, &call_row);
	inst.op[1] = cg_opd_imm((int64_t)(3 | (2 << 8) | (1 << 16) | ((int64_t)32 << 20)), 8);
	ask_operand_info(&inst, &info);
	CHECK_I64(info.is_call, 1);
	CHECK_I64(info.is_terminator, 0);
	CHECK_U64(list_length(info.implicit_uses), 4);
	CHECK(list_has(info.implicit_uses, A64_X0));
	CHECK(list_has(info.implicit_uses, A64_X1));
	CHECK(list_has(info.implicit_uses, A64_V1));
	CHECK(!list_has(info.implicit_uses, A64_V0));
	CHECK(list_has(info.implicit_uses, A64_X8));
	CHECK_U64(list_length(info.implicit_defs), 6);
	CHECK(list_has(info.implicit_defs, A64_X0));
	CHECK(list_has(info.implicit_defs, A64_X1));
	CHECK(list_has(info.implicit_defs, A64_V0));
	CHECK(list_has(info.implicit_defs, A64_V3));
	CHECK(!list_has(info.implicit_defs, A64_V4));

	/* Destroyed: x0 to x17, v0 to v7, v16 to v31; kept: x19, x29, v8 to v15. */
	CHECK_U64(list_length(info.clobbers), 42);
	CHECK(list_has(info.clobbers, A64_X0));
	CHECK(list_has(info.clobbers, A64_X8));
	CHECK(list_has(info.clobbers, A64_X17));
	CHECK(list_has(info.clobbers, A64_V0));
	CHECK(list_has(info.clobbers, A64_V7));
	CHECK(list_has(info.clobbers, A64_V16));
	CHECK(list_has(info.clobbers, A64_V31));
	CHECK(!list_has(info.clobbers, A64_V8));
	CHECK(!list_has(info.clobbers, A64_V15));
	CHECK(!list_has(info.clobbers, A64_X19));
	CHECK(!list_has(info.clobbers, A64_X29));
	described[A64_BL] = 1;

	/* An indirect call reads its callee. */
	call_row.shape = "RI";
	build_instruction(&inst, &call_row);
	inst.op[1] = cg_opd_imm(0, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], CG_USE);
	CHECK_U64(list_length(info.implicit_uses), 0);

	/* A return reads the registers its result is in: the mask is the x count and the V count times 16. */
	call_row.opcode = A64_RET;
	call_row.shape = "I";
	build_instruction(&inst, &call_row);
	ask_operand_info(&inst, &info);
	CHECK_I64(info.is_terminator, 1);
	CHECK_U64(list_length(info.implicit_uses), 0);

	inst.op[0] = cg_opd_imm(1 | (2 << 4), 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 3);
	CHECK(list_has(info.implicit_uses, A64_X0));
	CHECK(list_has(info.implicit_uses, A64_V0));
	CHECK(list_has(info.implicit_uses, A64_V1));

	inst.op[0] = cg_opd_imm(2 | (4 << 4), 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 6);
	CHECK(list_has(info.implicit_uses, A64_X1));
	CHECK(list_has(info.implicit_uses, A64_V3));
	described[A64_RET] = 1;

	/* The loop of a read-modify-write reads x9 and x10, writes x12 and destroys x13 and x15; it is neither a call nor a terminator. */
	call_row.opcode = A64_ATOMIC_RMW_LOOP;
	call_row.shape = "I";
	build_instruction(&inst, &call_row);
	ask_operand_info(&inst, &info);
	CHECK_I64(info.is_call, 0);
	CHECK_I64(info.is_terminator, 0);
	CHECK_U64(list_length(info.implicit_uses), 2);
	CHECK(list_has(info.implicit_uses, A64_X9));
	CHECK(list_has(info.implicit_uses, A64_X10));
	CHECK_U64(list_length(info.implicit_defs), 1);
	CHECK(list_has(info.implicit_defs, A64_X12));
	CHECK_U64(list_length(info.clobbers), 2);
	CHECK(list_has(info.clobbers, A64_X13));
	CHECK(list_has(info.clobbers, A64_X15));
	described[A64_ATOMIC_RMW_LOOP] = 1;

	/* The loop of an exchange reads x9, x10 and x11, writes x12 and destroys x15. */
	call_row.opcode = A64_CMPXCHG_LOOP;
	build_instruction(&inst, &call_row);
	ask_operand_info(&inst, &info);
	CHECK_I64(info.is_call, 0);
	CHECK_I64(info.is_terminator, 0);
	CHECK_U64(list_length(info.implicit_uses), 3);
	CHECK(list_has(info.implicit_uses, A64_X9));
	CHECK(list_has(info.implicit_uses, A64_X10));
	CHECK(list_has(info.implicit_uses, A64_X11));
	CHECK_U64(list_length(info.implicit_defs), 1);
	CHECK(list_has(info.implicit_defs, A64_X12));
	CHECK_U64(list_length(info.clobbers), 1);
	CHECK(list_has(info.clobbers, A64_X15));
	described[A64_CMPXCHG_LOOP] = 1;

	/* The general-dynamic sequence is a call that reads nothing, writes x0 among the result registers and destroys what a call destroys. */
	call_row.opcode = A64_TLS_GD;
	call_row.shape = "S";
	build_instruction(&inst, &call_row);
	ask_operand_info(&inst, &info);
	CHECK_I64(info.is_call, 1);
	CHECK_I64(info.is_terminator, 0);
	CHECK_U64(list_length(info.implicit_uses), 0);
	CHECK(list_has(info.implicit_defs, A64_X0));
	CHECK_U64(list_length(info.clobbers), 42);
	CHECK(list_has(info.clobbers, A64_X0));
	CHECK(list_has(info.clobbers, A64_X17));
	CHECK(!list_has(info.clobbers, A64_X19));
	described[A64_TLS_GD] = 1;

	/* An inline assembly statement reads, writes and destroys the registers its description lists, and is neither a call nor a terminator. */
	memset(&description, 0, sizeof(description));
	description.uses[0] = A64_X12;
	description.uses[1] = A64_V17;
	description.uses[2] = CG_REG_NONE;
	description.defs[0] = A64_X11;
	description.defs[1] = CG_REG_NONE;
	description.clobbers[0] = A64_X9;
	description.clobbers[1] = A64_V8;
	description.clobbers[2] = CG_REG_NONE;
	memset(&inst, 0, sizeof(inst));
	inst.opcode = A64_ASM;
	inst.inline_asm = &description;
	ask_operand_info(&inst, &info);
	CHECK_I64(info.is_call, 0);
	CHECK_I64(info.is_terminator, 0);
	CHECK_U64(list_length(info.implicit_uses), 2);
	CHECK(list_has(info.implicit_uses, A64_X12));
	CHECK(list_has(info.implicit_uses, A64_V17));
	CHECK_U64(list_length(info.implicit_defs), 1);
	CHECK(list_has(info.implicit_defs, A64_X11));
	CHECK_U64(list_length(info.clobbers), 2);
	CHECK(list_has(info.clobbers, A64_X9));
	CHECK(list_has(info.clobbers, A64_V8));
	described[A64_ASM] = 1;

	/* Every opcode has been described. */
	for (opcode = 1;
	     opcode < A64_OP_LIMIT;
	     opcode++)
		CHECK_I64(described[opcode], 1);
}

/* Checks successors: each terminator names the blocks it can reach, in the order of its operands, and a table jump and a return name none. */
static void
test_a64_successors(void)
{
	struct cg_inst inst;
	struct zc_vec succs;
	uint32_t *items;

	zc_vec_init(&succs, sizeof(uint32_t));

	/* An unconditional branch and a table entry name their one block. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = A64_B;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_block(7);
	a64_successors(&inst, &succs);
	inst.opcode = A64_JT_TARGET;
	inst.op[0] = cg_opd_block(9);
	a64_successors(&inst, &succs);

	/* A conditional branch and a compare-branch name the block in the second operand. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = A64_BCOND;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_imm(A64_CC_NE, 4);
	inst.op[1] = cg_opd_block(3);
	a64_successors(&inst, &succs);
	inst.opcode = A64_CBNZ;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 4);
	inst.op[1] = cg_opd_block(5);
	a64_successors(&inst, &succs);
	inst.opcode = A64_CBZ;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 4);
	inst.op[1] = cg_opd_block(6);
	a64_successors(&inst, &succs);
	inst.opcode = A64_TBZ;
	inst.operand_count = 3;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 4);
	inst.op[1] = cg_opd_imm(3, 4);
	inst.op[2] = cg_opd_block(8);
	a64_successors(&inst, &succs);
	inst.opcode = A64_TBNZ;
	inst.op[2] = cg_opd_block(10);
	a64_successors(&inst, &succs);

	/* The table jump and the return add nothing. */
	inst.opcode = A64_JMP_TABLE;
	a64_successors(&inst, &succs);
	inst.opcode = A64_RET;
	a64_successors(&inst, &succs);

	CHECK_U64(succs.count, 7);
	items = (uint32_t *)succs.items;
	CHECK_U64(items[0], 7);
	CHECK_U64(items[1], 9);
	CHECK_U64(items[2], 3);
	CHECK_U64(items[3], 5);
	CHECK_U64(items[4], 6);
	CHECK_U64(items[5], 8);
	CHECK_U64(items[6], 10);

	zc_vec_free(&succs);
}

/* Checks lower floating operations: every floating operation of IR is handed on and comes back as the one instruction of its own (the details are the tests of test_a64_fp). */
static void
test_a64_lower_floating_operations(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f32 v2, i32 v3) -> f64 {",
		"b0:",
		"  v4 = fadd.f64 v1, v1",
		"  v5 = fsub.f64 v4, v1",
		"  v6 = fmul.f64 v5, v4",
		"  v7 = fdiv.f64 v6, v5",
		"  v8 = fneg.f64 v7",
		"  v9 = fcmp.flt.f64 v8, v1",
		"  v10 = sitofp.f64.i32 v3",
		"  v11 = uitofp.f64.i32 v3",
		"  v12 = fptosi.i32.f64 v10",
		"  v13 = fptoui.i32.f64 v11",
		"  v14 = fpext.f64.f32 v2",
		"  v15 = fptrunc.f32.f64 v14",
		"  ret v8",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMOV v0.8, %v0.8",
		"0: FMOV v1.4, %v1.4",
		"0: MOV v2.4, %x0.4",
		"0: B b1",
		"1: FADD v3.8, v0.8, v0.8",
		"1: FSUB v4.8, v3.8, v0.8",
		"1: FMUL v5.8, v4.8, v3.8",
		"1: FDIV v6.8, v5.8, v4.8",
		"1: FNEG v7.8, v6.8",
		"1: FCMP v7.8, v0.8",
		"1: CSET v8.4, mi",
		"1: SCVTF v9.8, v2.4",
		"1: UCVTF v10.8, v2.4",
		"1: FCVTZS v11.4, v9.8",
		"1: FCVTZU v12.4, v10.8",
		"1: FCVT v13.8, v1.4",
		"1: FCVT v14.4, v13.8",
		"1: FMOV %v0.8, v7.8",
		"1: RET mask=16",
		NULL
	};

	/* The float and double come in v0 and v1 and the integer in x0; a less-than reads the minus flag; the result is returned in v0. */
	expect_function("floating", ir, "f", expected);
}

/* Checks lower c17 operations: the stack position, the atomic operations and the fence are lowered (the details are the tests of test_a64_c17). */
static void
test_a64_lower_c17_operations(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = stacksave",
		"  stackrestore v3",
		"  v4 = atomic.load.i32 [v1] acquire",
		"  atomic.store.i32 [v1], v2 release",
		"  v5 = atomic.rmw.add.i32 [v1], v2 seq_cst",
		"  fence seq_cst",
		"  ret v4",
		"}",
		"func $g global (i64 v1, i64 v2, i64 v3) -> i32 {",
		"b0:",
		"  v4 = cmpxchg.i64 [v1], [v2], v3 seq_cst seq_cst",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected_f[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.4, %x1.4",
		"0: B b1",
		"1: MOV_FROM_SP v2.8",
		"1: MOV_TO_SP v2.8",
		"1: LDAR v3.4, [v0+0].4",
		"1: STLR v1.4, [v0+0].4",
		"1: MOV %x9.8, v0.8",
		"1: MOV %x10.8, v1.8",
		"1: ATOMIC_RMW_LOOP $1",
		"1: MOV v4.4, %x12.4",
		"1: DMB $0",
		"1: MOV %x0.4, v3.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const expected_g[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: MOV v2.8, %x2.8",
		"0: B b1",
		"1: MOV %x9.8, v0.8",
		"1: LDR %x10.8, [v1+0].8",
		"1: MOV %x11.8, v2.8",
		"1: CMPXCHG_LOOP $0",
		"1: CMP %x12.8, %x10.8",
		"1: CSET v3.4, eq",
		"1: MOV v4.8, %x12.8",
		"1: BCOND eq, b3",
		"1: B b2",
		"2: STR v4.8, [v1+0].8",
		"2: B b3",
		"3: MOV %x0.4, v3.4",
		"3: RET mask=1",
		NULL
	};

	expect_function("c17 operations", ir, "f", expected_f);
	expect_function("c17 exchange", ir, "g", expected_g);
}

/* Checks the frame address: the frame pointer register x29 is copied into the result. */
static void
test_a64_lower_frameaddr(void)
{
	static const char *const ir[] = {
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = frameaddr",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: MOV v0.8, %x29.8",
		"1: MOV %x0.8, v0.8",
		"1: RET mask=1",
		NULL
	};

	expect_function("frame address", ir, "f", expected);
}

/* Checks the return address: x30 is loaded from the frame record, just above x29. */
static void
test_a64_lower_retaddr(void)
{
	static const char *const ir[] = {
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = retaddr",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: LDR v0.8, [%x29+8].8",
		"1: MOV %x0.8, v0.8",
		"1: RET mask=1",
		NULL
	};

	expect_function("return address", ir, "f", expected);
}

/* Checks unsigned and signed 64-bit high-multiply lowering to UMULH and SMULH. */
static void
test_a64_lower_mulh(void)
{
	static const char *const ir[] = {
		"func $h global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = mulhu.i64 v1, v2",
		"  v4 = mulhs.i64 v3, v2",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: UMULH v2.8, v0.8, v1.8",
		"1: SMULH v3.8, v2.8, v1.8",
		"1: MOV %x0.8, v3.8",
		"1: RET mask=1",
		NULL
	};

	/* Verifies the exact lowered UMULH/SMULH instructions and operands. */
	expect_function("high multiply", ir, "h", expected);
}

/* Returns the first instruction of a machine function with an opcode, or NULL. */
static const struct cg_inst *
find_instruction(
	const struct cg_func *func,
	uint32_t opcode)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;

	/* Looks through the blocks in order. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode == opcode)
				return inst;
		}
	}

	/* None. */
	return NULL;
}

/* Checks a list of registers against the expected one. */
static void
check_register_list(
	const char *name,
	const cg_reg *actual,
	const cg_reg *expected,
	unsigned count)
{
	unsigned number;

	/* The list has the expected length and order, and ends with CG_REG_NONE. */
	if (list_length(actual) != count)
		printf("  list %s has %u registers, expected %u\n", name, list_length(actual), count);

	CHECK_U64(list_length(actual), count);
	for (number = 0;
	     number < count && actual[number] != CG_REG_NONE;
	     number++)
		CHECK_U64(actual[number], expected[number]);
}

/* Checks one operand of an inline assembly description. */
static void
check_asm_operand(
	const struct cg_asm *description,
	unsigned number,
	enum cg_asm_kind kind,
	cg_reg reg,
	unsigned size,
	int64_t imm)
{
	const struct cg_asm_operand *operand;

	operand = &description->operands[number];
	CHECK_U64(operand->kind, kind);
	if (kind == CG_ASM_IMM) {
		CHECK_I64(operand->imm, imm);
	} else {
		CHECK_U64(operand->reg, reg);
		CHECK_U64(operand->size, size);
	}
}

/* Checks the three register lists of an inline assembly description: each is the given registers in order. */
static void
check_asm_lists(
	const struct cg_asm *description,
	const cg_reg *uses,
	unsigned use_count,
	const cg_reg *defs,
	unsigned def_count,
	const cg_reg *clobbers,
	unsigned clobber_count)
{
	check_register_list("asm uses", description->uses, uses, use_count);
	check_register_list("asm defs", description->defs, defs, def_count);
	check_register_list("asm clobbers", description->clobbers, clobbers, clobber_count);
}

/* Lowers a function and returns its instruction of the inline assembly after comparing the machine code; the fixture stays open for the caller. */
static const struct cg_inst *
lower_asm_function(
	struct fixture *fx,
	const char *name,
	const char *const *ir_lines,
	const char *function,
	const char *const *expected_lines)
{
	struct zc_buf actual;
	struct zc_buf expected;

	fixture_parse(fx, ir_lines);
	if (fx->parsed)
		fixture_lower(fx, function);

	if (!fx->lowered)
		return NULL;

	zc_buf_init(&actual);
	zc_buf_init(&expected);
	print_function(&actual, &fx->module, &fx->func);
	join_lines(&expected, expected_lines);
	zc_buf_putc(&expected, 0);
	compare_text(name, (const char *)actual.data, (const char *)expected.data);
	zc_buf_free(&actual);
	zc_buf_free(&expected);

	return find_instruction(&fx->func, A64_ASM);
}

/* Checks the lowering of inline assembly: where the operands are put, the lists of the description and the callee-saved registers it records. */
static void
test_a64_lower_asm(void)
{
	static const char *const time_ir[] = {
		"func $f global () -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  asm \"mrs %0, cntvct_el0\" (out r.i64 [v1]) !volatile",
		"  v2 = load.i64 [v1+0] align 8",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const time_expected[] = {
		"0: B b1",
		"1: ADD v0.8, [s0+0].8",
		"1: ASM",
		"1: STR %x9.8, [v0+0].8",
		"1: LDR v1.8, [v0+0].8",
		"1: MOV %x0.8, v1.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const mixed_ir[] = {
		"func $g global (i64 v1, i64 v2) -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  asm \"T\" (out& r.i64 [v3], in r.i64 v1, in m.void [v2]) clobber(\"x9\", \"x10\")",
		"  v4 = load.i64 [v3+0] align 8",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const mixed_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: ADD v2.8, [s0+0].8",
		"1: MOV %x12.8, v0.8",
		"1: MOV %x13.8, v1.8",
		"1: ASM",
		"1: STR %x11.8, [v2+0].8",
		"1: LDR v3.8, [v2+0].8",
		"1: MOV %x0.8, v3.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const match_ir[] = {
		"func $h global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"add %w0, %w1, #%2\" (out r.i32 [v2], in 0.i32 v1, in i.i32 40) clobber(\"x19\", \"v8\")",
		"  v3 = load.i32 [v2+0] align 4",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const match_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: ADD v1.8, [s0+0].8",
		"1: MOV %x9.4, v0.4",
		"1: ASM",
		"1: STR %x9.4, [v1+0].4",
		"1: LDR v2.4, [v1+0].4",
		"1: MOV %x0.4, v2.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const float_ir[] = {
		"func $d global (f64 v1, f64 v2) -> f64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  asm \"fadd %d0, %d1, %d2\" (out w.f64 [v3], in w.f64 v1, in w.f64 v2) !volatile",
		"  v4 = load.f64 [v3+0] align 8",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const float_expected[] = {
		"0: FMOV v0.8, %v0.8",
		"0: FMOV v1.8, %v1.8",
		"0: B b1",
		"1: ADD v2.8, [s0+0].8",
		"1: FMOV %v17.8, v0.8",
		"1: FMOV %v18.8, v1.8",
		"1: ASM",
		"1: STR_FP %v16.8, [v2+0].8",
		"1: LDR_FP v3.8, [v2+0].8",
		"1: FMOV %v0.8, v3.8",
		"1: RET mask=16",
		NULL
	};
	static const char *const float_match_ir[] = {
		"func $m global (f64 v1) -> f64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"fsqrt %d0, %d0\" (out w.f64 [v2], in 0.f64 v1) !volatile",
		"  v3 = load.f64 [v2+0] align 8",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const float_match_expected[] = {
		"0: FMOV v0.8, %v0.8",
		"0: B b1",
		"1: ADD v1.8, [s0+0].8",
		"1: FMOV %v16.8, v0.8",
		"1: ASM",
		"1: STR_FP %v16.8, [v1+0].8",
		"1: LDR_FP v2.8, [v1+0].8",
		"1: FMOV %v0.8, v2.8",
		"1: RET mask=16",
		NULL
	};
	static const cg_reg float_match_uses[] = { A64_V16 };
	static const cg_reg float_match_defs[] = { A64_V16 };
	static const cg_reg time_defs[] = { A64_X9 };
	static const cg_reg mixed_uses[] = { A64_X12, A64_X13 };
	static const cg_reg mixed_defs[] = { A64_X11 };
	static const cg_reg mixed_clobbers[] = { A64_X9, A64_X10 };
	static const cg_reg match_uses[] = { A64_X9 };
	static const cg_reg match_defs[] = { A64_X9 };
	static const cg_reg match_clobbers[] = { A64_X19, A64_V8 };
	static const cg_reg float_uses[] = { A64_V17, A64_V18 };
	static const cg_reg float_defs[] = { A64_V16 };
	struct fixture fx;
	const struct cg_inst *inst;

	/* One output: the register is stored to the slot after the statement. */
	inst = lower_asm_function(&fx, "asm output", time_ir, "f", time_expected);
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK(inst->inline_asm != NULL);
		CHECK_U64(inst->operand_count, 0);
		CHECK_STR(inst->inline_asm->text, "mrs %0, cntvct_el0");
		CHECK_U64(inst->inline_asm->operand_count, 1);
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, A64_X9, 8, 0);
		check_asm_lists(inst->inline_asm, NULL, 0, time_defs, 1, NULL, 0);
		CHECK_U64(fx.func.used_callee_saved, 0);
	}

	fixture_close(&fx);

	/* An early output, a register input, a memory input and two clobbers: the clobbers are avoided, and the memory operand holds its address. */
	inst = lower_asm_function(&fx, "asm registers", mixed_ir, "g", mixed_expected);
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->inline_asm->operand_count, 3);
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, A64_X11, 8, 0);
		check_asm_operand(inst->inline_asm, 1, CG_ASM_REG, A64_X12, 8, 0);
		check_asm_operand(inst->inline_asm, 2, CG_ASM_MEM, A64_X13, 8, 0);
		check_asm_lists(inst->inline_asm, mixed_uses, 2, mixed_defs, 1, mixed_clobbers, 2);
	}

	fixture_close(&fx);

	/* A matching input shares the register of its output, an immediate is written as it is, and the callee-saved registers the statement destroys are recorded for the prologue. */
	inst = lower_asm_function(&fx, "asm match", match_ir, "h", match_expected);
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->inline_asm->operand_count, 3);
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, A64_X9, 4, 0);
		check_asm_operand(inst->inline_asm, 1, CG_ASM_REG, A64_X9, 4, 0);
		check_asm_operand(inst->inline_asm, 2, CG_ASM_IMM, CG_REG_NONE, 0, 40);
		check_asm_lists(inst->inline_asm, match_uses, 1, match_defs, 1, match_clobbers, 2);
		CHECK_U64(fx.func.used_callee_saved, ((uint64_t)1 << A64_X19) | ((uint64_t)1 << A64_V8));
	}

	fixture_close(&fx);

	/* V registers: the output and the inputs are in V registers, in the order of the table. */
	inst = lower_asm_function(&fx, "asm floating", float_ir, "d", float_expected);
	CHECK(inst != NULL);
	if (inst != NULL) {
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, A64_V16, 8, 0);
		check_asm_operand(inst->inline_asm, 1, CG_ASM_REG, A64_V17, 8, 0);
		check_asm_operand(inst->inline_asm, 2, CG_ASM_REG, A64_V18, 8, 0);
		check_asm_lists(inst->inline_asm, float_uses, 2, float_defs, 1, NULL, 0);
	}

	fixture_close(&fx);

	/* A floating input matching a floating output shares its register. */
	inst = lower_asm_function(&fx, "asm floating match", float_match_ir, "m", float_match_expected);
	CHECK(inst != NULL);
	if (inst != NULL) {
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, A64_V16, 8, 0);
		check_asm_operand(inst->inline_asm, 1, CG_ASM_REG, A64_V16, 8, 0);
		check_asm_lists(inst->inline_asm, float_match_uses, 1, float_match_defs, 1, NULL, 0);
	}

	fixture_close(&fx);
}

/* Checks that an operand of a register variable is put in the register its variable names, and that a callee-saved one is recorded for the prologue. */
static void
test_a64_lower_asm_register_variable(void)
{
	static const char *const fixed_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"T\" (out r@x1.i64 [v2], in r@x2.i64 v1) !volatile",
		"  v3 = load.i64 [v2+0] align 8",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const fixed_expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: ADD v1.8, [s0+0].8",
		"1: MOV %x2.8, v0.8",
		"1: ASM",
		"1: STR %x1.8, [v1+0].8",
		"1: LDR v2.8, [v1+0].8",
		"1: MOV %x0.8, v2.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const saved_ir[] = {
		"func $g global () -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  asm \"T\" (out r@x19.i64 [v1]) !volatile",
		"  v2 = load.i64 [v1+0] align 8",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const saved_expected[] = {
		"0: B b1",
		"1: ADD v0.8, [s0+0].8",
		"1: ASM",
		"1: STR %x19.8, [v0+0].8",
		"1: LDR v1.8, [v0+0].8",
		"1: MOV %x0.8, v1.8",
		"1: RET mask=1",
		NULL
	};
	static const cg_reg fixed_uses[] = { A64_X2 };
	static const cg_reg fixed_defs[] = { A64_X1 };
	static const cg_reg saved_defs[] = { A64_X19 };
	struct fixture fx;
	const struct cg_inst *inst;

	/* The output is in x1 and the input in x2, as the variables name them. */
	inst = lower_asm_function(&fx, "asm register variables", fixed_ir, "f", fixed_expected);
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->inline_asm->operand_count, 2);
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, A64_X1, 8, 0);
		check_asm_operand(inst->inline_asm, 1, CG_ASM_REG, A64_X2, 8, 0);
		check_asm_lists(inst->inline_asm, fixed_uses, 1, fixed_defs, 1, NULL, 0);
		CHECK_U64(fx.func.used_callee_saved, 0);
	}

	fixture_close(&fx);

	/* An output in a callee-saved register is saved by the prologue. */
	inst = lower_asm_function(&fx, "asm register variable saved", saved_ir, "g", saved_expected);
	CHECK(inst != NULL);
	if (inst != NULL) {
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, A64_X19, 8, 0);
		check_asm_lists(inst->inline_asm, NULL, 0, saved_defs, 1, NULL, 0);
		CHECK_U64(fx.func.used_callee_saved, (uint64_t)1 << A64_X19);
	}

	fixture_close(&fx);
}

/* Checks that an inline assembly statement that needs more registers than the target has, or that has a register variable in a spill scratch register, is refused with one diagnostic. */
static void
test_a64_lower_asm_no_register(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"x\" (out r.i64 [v2], in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1) !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const scratch_ir[] = {
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  asm \"x\" (in r@x16.i64 v1) !volatile",
		"  ret",
		"}",
		NULL
	};
	struct fixture fx;
	FILE *stream;
	char *message;
	size_t message_size;
	int status;

	fixture_parse(&fx, ir);
	if (fx.parsed) {
		message = NULL;
		message_size = 0;
		stream = open_memstream(&message, &message_size);
		CHECK(stream != NULL);
		if (stream != NULL) {
			fx.diag.stream = stream;
			fx.ir = fixture_function(&fx, "f");
			cg_func_init(&fx.func, &fx.arena, "f");
			fx.lowered = 1;
			status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
			CHECK_I64(status, -1);
			CHECK_U64(fx.diag.error_count, 1);
			fclose(stream);
			CHECK(message != NULL && strstr(message, "f: no register is left for asm operand 25") != NULL);
			free(message);
		}
	}

	fixture_close(&fx);

	/* A register variable in a spill scratch register would be overwritten by the reload of a later input. */
	fixture_parse(&fx, scratch_ir);
	if (fx.parsed) {
		message = NULL;
		message_size = 0;
		stream = open_memstream(&message, &message_size);
		CHECK(stream != NULL);
		if (stream != NULL) {
			fx.diag.stream = stream;
			fx.ir = fixture_function(&fx, "f");
			cg_func_init(&fx.func, &fx.arena, "f");
			fx.lowered = 1;
			status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
			CHECK_I64(status, -1);
			CHECK_U64(fx.diag.error_count, 1);
			fclose(stream);
			CHECK(message != NULL && strstr(message, "f: register variable in x16, which this compiler keeps for spill code, is not supported") != NULL);
			free(message);
		}
	}

	fixture_close(&fx);
}

/* Checks drop-extend: redundant zext/sext become 8-byte copies, while boundary sext stays. */
static void
test_a64_lower_drop_extend(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = icmp.slt.i32 v1, 10",
		"  v4 = zext.i64.i32 v3",
		"  v5 = trunc.i8.i64 v4",
		"  v6 = sext.i64.i8 v5",
		"  v7 = and.i64 v2, 255",
		"  v8 = trunc.i8.i64 v7",
		"  v9 = sext.i64.i8 v8",
		"  v10 = add.i64 v4, v6",
		"  v11 = add.i64 v10, v9",
		"  ret v11",
		"}",
		NULL
	};
	struct fixture fx;
	unsigned uxtw_count;
	unsigned sxtb_count;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t inst_number;
	int status;

	/* With drop-extend and wide-copy: v4 and v6 drop, while v9 (8 bits > 7) keeps sxtb. */
	fixture_parse(&fx, ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			block = cg_block_at(&fx.func, 1);
			uxtw_count = 0;
			sxtb_count = 0;
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode == A64_UXTW)
					uxtw_count++;
				else if (inst->opcode == A64_SXTB)
					sxtb_count++;
			}

			CHECK_U64(uxtw_count, 0);
			CHECK_U64(sxtb_count, 1);
		}
	}

	fixture_close(&fx);
}

/* Checks load+extend fusion (including volatile) and non-fusion cases. */
static void
test_a64_lower_load_extend_fusion(void)
{
	static const char *const fused_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = load.i8 [v1] align 1",
		"  v3 = zext.i32.i8 v2",
		"  v4 = load.i16 [v1] align 2 !volatile",
		"  v5 = sext.i64.i16 v4",
		"  v6 = load.i32 [v1] align 4",
		"  v7 = sext.i64.i32 v6",
		"  v8 = zext.i64.i32 v3",
		"  v9 = add.i64 v5, v7",
		"  v10 = add.i64 v9, v8",
		"  ret v10",
		"}",
		NULL
	};
	static const char *const unfused_ir[] = {
		"func $g global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = load.i8 [v1] align 1",
		"  store.i8 [v1], 1 align 1",
		"  v3 = sext.i64.i8 v2",
		"  v4 = load.i8 [v1] align 1",
		"  v5 = sext.i64.i8 v4",
		"  v6 = zext.i64.i8 v4",
		"  v7 = load.i8 [v1] align 1",
		"  v7 = copy.i8 3",
		"  v8 = sext.i64.i8 v7",
		"  v9 = load.i8 [v1] align 1",
		"  br b1",
		"b1:",
		"  v10 = sext.i64.i8 v9",
		"  v11 = add.i64 v3, v6",
		"  v12 = add.i64 v11, v8",
		"  v13 = add.i64 v12, v10",
		"  ret v13",
		"}",
		NULL
	};
	struct fixture fx;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned ldr_count;
	unsigned signed_ldr_count;
	unsigned uxtb_count;
	unsigned sxtb_count;
	int status;

	/* Fused cases: 1 ldrb, 1 ldrsh, 1 ldrsw; no uxtb/uxtw/sxth/sxtw. */
	fixture_parse(&fx, fused_ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			block = cg_block_at(&fx.func, 1);
			ldr_count = 0;
			signed_ldr_count = 0;
			uxtb_count = 0;
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode == A64_LDR) {
					ldr_count++;
					if (inst->operand_count == 3)
						signed_ldr_count++;
				} else if (inst->opcode == A64_UXTB || inst->opcode == A64_UXTW ||
					   inst->opcode == A64_SXTH || inst->opcode == A64_SXTW) {
					uxtb_count++;
				}
			}

			CHECK_U64(ldr_count, 3);
			CHECK_U64(signed_ldr_count, 2);
			CHECK_U64(uxtb_count, 0);
		}
	}

	fixture_close(&fx);

	/* Unfused cases keep separate sxtb instructions. */
	fixture_parse(&fx, unfused_ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "g");
		fx.ir->passes = IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND;
		cg_func_init(&fx.func, &fx.arena, "g");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			sxtb_count = 0;
			signed_ldr_count = 0;
			for (block_number = 0;
			     block_number < cg_block_count(&fx.func);
			     block_number++) {
				block = cg_block_at(&fx.func, block_number);
				for (inst_number = 0;
				     inst_number < cg_inst_count(block);
				     inst_number++) {
					inst = cg_inst_at(block, inst_number);
					if (inst->opcode == A64_SXTB)
						sxtb_count++;
					if (inst->opcode == A64_LDR && inst->operand_count == 3)
						signed_ldr_count++;
				}
			}

			CHECK_U64(sxtb_count, 4);
			CHECK_U64(signed_ldr_count, 0);
		}
	}

	fixture_close(&fx);
}

/* Checks every ir opcode covered: every operation has been seen by a test, so that none is left unlowered unnoticed. */
static void
test_a64_every_ir_opcode_covered(void)
{
	unsigned op;

	/* Every operation was lowered by some test. */
	for (op = 0;
	     op <= IR_UNREACHABLE;
	     op++) {
		if (!covered_operations[op])
			printf("  operation %s was never lowered\n", ir_op_name((enum ir_op)op));

		CHECK_I64(covered_operations[op], 1);
	}
}

/* Checks wide-copy: narrow copy and trunc become full-width copies, and an int loop drops same-register moves after allocation. */
static void
test_a64_lower_wide_copy(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2) -> i8 {",
		"b0:",
		"  v3 = trunc.i32.i64 v1",
		"  v4 = copy.i32 v3",
		"  v5 = trunc.i8.i32 v4",
		"  v6 = copy.i8 v5",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const loop_ir[] = {
		"func $g global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = copy.i32 0",
		"  v3 = copy.i32 0",
		"  br b1",
		"b1:",
		"  v4 = icmp.slt.i32 v3, v1",
		"  cbr v4, b2, b3",
		"b2:",
		"  v5 = add.i32 v2, v3",
		"  v6 = copy.i32 v5",
		"  v7 = add.i32 v3, 1",
		"  v8 = copy.i32 v7",
		"  v2 = copy.i32 v6",
		"  v3 = copy.i32 v8",
		"  br b1",
		"b3:",
		"  ret v2",
		"}",
		NULL
	};
	struct fixture fx;
	const struct cg_block *block;
	const struct cg_inst *inst;
	struct cg_operand_info info;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned copy_count;
	unsigned self_mov_count;
	int status;

	/* Without the pass, narrow moves keep 4-byte width. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		block = cg_block_at(&fx.func, 1);
		inst = cg_inst_at(block, 0);
		CHECK_U64(inst->opcode, A64_MOV);
		CHECK_U64(inst->op[0].size, 4);
		a64_operand_info(inst, &info);
		CHECK_U64(info.is_copy, 0);
	}

	fixture_close(&fx);

	/* With wide-copy, narrow copy and trunc emit 8-byte register moves that operand_info marks as copies. */
	fixture_parse(&fx, ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_WIDE_COPY;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			block = cg_block_at(&fx.func, 1);
			copy_count = 0;
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode != A64_MOV)
					continue;

				a64_operand_info(inst, &info);
				if (info.is_copy) {
					CHECK_U64(inst->op[0].size, 8);
					CHECK_U64(inst->op[1].size, 8);
					copy_count++;
				}
			}

			CHECK_U64(copy_count, 4);
		}
	}

	fixture_close(&fx);

	/* An int loop compiled with wide-copy leaves no same-register mov after allocation. */
	fixture_parse(&fx, loop_ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "g");
		fx.ir->passes = IR_PASS_WIDE_COPY;
		cg_func_init(&fx.func, &fx.arena, "g");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			cg_func_compute_cfg(&fx.func, &a64_cg_target_ops);
			status = cg_allocate(&fx.func, &a64_cg_target_ops, 1, &fx.diag);
			CHECK_I64(status, 0);
			self_mov_count = 0;
			for (block_number = 0;
			     block_number < cg_block_count(&fx.func);
			     block_number++) {
				block = cg_block_at(&fx.func, block_number);
				for (inst_number = 0;
				     inst_number < cg_inst_count(block);
				     inst_number++) {
					inst = cg_inst_at(block, inst_number);
					if (inst->opcode == A64_MOV &&
					    inst->op[0].kind == CG_OPD_REG &&
					    inst->op[1].kind == CG_OPD_REG &&
					    inst->op[0].u.reg == inst->op[1].u.reg)
						self_mov_count++;
				}
			}

			CHECK_U64(self_mov_count, 0);
		}
	}

	fixture_close(&fx);
}

/* Checks test-branch lowering: cbz/cbnz for zero compares, tbz/tbnz for sign bits and single-bit AND tests, and all rejection guards. */
static void
test_a64_lower_test_branch(void)
{
	static const char *const ir_cbz[] = {
		"func $f global (i32 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.eq.i32 v1, 0",
		"  cbr v3, b1, b2",
		"b1:",
		"  v4 = icmp.ne.i64 v2, 0",
		"  cbr v4, b2, b3",
		"b2:",
		"  ret 1",
		"b3:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const mir_cbz[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: CBZ v0.4, b2",
		"1: B b3",
		"2: CBNZ v1.8, b3",
		"2: B b4",
		"3: MOVZ %x0.4, $1, $0",
		"3: RET mask=1",
		"4: MOVZ %x0.4, $0, $0",
		"4: RET mask=1",
		NULL
	};
	static const char *const ir_i8[] = {
		"func $f global (i8 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.eq.i8 v1, 0",
		"  cbr v2, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const mir_i8_no_cbz[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: UXTB v2.4, v0.4",
		"1: CMP v2.4, $0",
		"1: BCOND eq, b2",
		"1: B b3",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $0, $0",
		"3: RET mask=1",
		NULL
	};
	static const char *const ir_i8_load[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = load.i8 [v1] align 1",
		"  v3 = icmp.eq.i8 v2, 0",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const mir_i8_load_cbz[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: LDR v1.4, [v0+0].1",
		"1: CBZ v1.4, b2",
		"1: B b3",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $0, $0",
		"3: RET mask=1",
		NULL
	};
	static const char *const ir_sign_and_bit[] = {
		"func $f global (i32 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i32 v1, 0",
		"  cbr v3, b1, b2",
		"b1:",
		"  v4 = icmp.sge.i64 v2, 0",
		"  cbr v4, b2, b3",
		"b2:",
		"  v5 = and.i64 v2, 1099511627776",
		"  v6 = icmp.ne.i64 v5, 0",
		"  cbr v6, b3, b4",
		"b3:",
		"  v7 = and.i32 v1, 32",
		"  v8 = icmp.eq.i32 v7, 0",
		"  cbr v8, b4, b5",
		"b4:",
		"  ret 1",
		"b5:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const mir_sign_and_bit[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: TBNZ v0.4, $31, b2",
		"1: B b3",
		"2: TBZ v1.8, $63, b3",
		"2: B b4",
		"3: TBNZ v1.8, $40, b4",
		"3: B b5",
		"4: TBZ v0.4, $5, b5",
		"4: B b6",
		"5: MOVZ %x0.4, $1, $0",
		"5: RET mask=1",
		"6: MOVZ %x0.4, $0, $0",
		"6: RET mask=1",
		NULL
	};
	static const char *const ir_and_multi_use[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = and.i32 v1, 8",
		"  v3 = icmp.ne.i32 v2, 0",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret v2",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const ir_and_not_adjacent[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = and.i32 v1, 8",
		"  v3 = add.i32 v1, 1",
		"  v4 = icmp.ne.i32 v2, 0",
		"  cbr v4, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	struct fixture fx;
	const struct cg_block *block;
	const struct cg_inst *inst;
	struct zc_buf actual;
	struct zc_buf expected;
	uint32_t b;
	uint32_t i;
	int status;
	int saw_tb;

	/* CBZ/CBNZ for I32 and I64 zero comparisons when test-branch is active. */
	fixture_parse(&fx, ir_cbz);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_TEST_BRANCH;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			zc_buf_init(&actual);
			zc_buf_init(&expected);
			print_function(&actual, &fx.module, &fx.func);
			join_lines(&expected, mir_cbz);
			zc_buf_putc(&expected, 0);
			compare_text("cbz/cbnz", (const char *)actual.data, (const char *)expected.data);
			zc_buf_free(&actual);
			zc_buf_free(&expected);
		}
	}
	fixture_close(&fx);

	/* I8 parameter with unknown upper bits must NOT lower to CBZ. */
	fixture_parse(&fx, ir_i8);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_TEST_BRANCH | IR_PASS_DROP_EXTEND;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			zc_buf_init(&actual);
			zc_buf_init(&expected);
			print_function(&actual, &fx.module, &fx.func);
			join_lines(&expected, mir_i8_no_cbz);
			zc_buf_putc(&expected, 0);
			compare_text("i8 parameter stays cmp", (const char *)actual.data, (const char *)expected.data);
			zc_buf_free(&actual);
			zc_buf_free(&expected);
		}
	}
	fixture_close(&fx);

	/* I8 load with drop-extend width <= 8 may lower to CBZ w. */
	fixture_parse(&fx, ir_i8_load);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_TEST_BRANCH | IR_PASS_DROP_EXTEND;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			zc_buf_init(&actual);
			zc_buf_init(&expected);
			print_function(&actual, &fx.module, &fx.func);
			join_lines(&expected, mir_i8_load_cbz);
			zc_buf_putc(&expected, 0);
			compare_text("i8 load with width", (const char *)actual.data, (const char *)expected.data);
			zc_buf_free(&actual);
			zc_buf_free(&expected);
		}
	}
	fixture_close(&fx);

	/* Signed < 0 / >= 0 and (x & 2^k) == 0 / != 0 lower to TBZ/TBNZ. */
	fixture_parse(&fx, ir_sign_and_bit);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_TEST_BRANCH;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			zc_buf_init(&actual);
			zc_buf_init(&expected);
			print_function(&actual, &fx.module, &fx.func);
			join_lines(&expected, mir_sign_and_bit);
			zc_buf_putc(&expected, 0);
			compare_text("tbz/tbnz", (const char *)actual.data, (const char *)expected.data);
			zc_buf_free(&actual);
			zc_buf_free(&expected);
		}
	}
	fixture_close(&fx);

	/* Multi-use AND result does not fuse into TBZ/TBNZ. */
	fixture_parse(&fx, ir_and_multi_use);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_TEST_BRANCH;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			saw_tb = 0;
			for (b = 0; b < cg_block_count(&fx.func); b++) {
				block = cg_block_at(&fx.func, b);
				for (i = 0; i < cg_inst_count(block); i++) {
					inst = cg_inst_at(block, i);
					if (inst->opcode == A64_TBZ || inst->opcode == A64_TBNZ)
						saw_tb = 1;
				}
			}
			CHECK_I64(saw_tb, 0);
		}
	}
	fixture_close(&fx);

	/* Non-adjacent AND and ICMP do not fuse into TBZ/TBNZ. */
	fixture_parse(&fx, ir_and_not_adjacent);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_TEST_BRANCH;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			saw_tb = 0;
			for (b = 0; b < cg_block_count(&fx.func); b++) {
				block = cg_block_at(&fx.func, b);
				for (i = 0; i < cg_inst_count(block); i++) {
					inst = cg_inst_at(block, i);
					if (inst->opcode == A64_TBZ || inst->opcode == A64_TBNZ)
						saw_tb = 1;
				}
			}
			CHECK_I64(saw_tb, 0);
		}
	}
	fixture_close(&fx);
}

/* Checks indexed/extended addressing, shifted/extended ALU, constant multiply, and 3-register address_code. */
static void
test_a64_lower_address_and_alu(void)
{
	static const char *const ir_idx[] = {
		"func $f global (i64 v1, i32 v2, i64 v3) -> i32 {",
		"b0:",
		"  v4 = sext.i64.i32 v2",
		"  v5 = shl.i64 v4, 2",
		"  v6 = add.i64 v1, v5",
		"  v7 = load.i32 [v6+0] align 4",
		"  v8 = zext.i64.i32 v2",
		"  v9 = shl.i64 v8, 3",
		"  v10 = add.i64 v1, v9",
		"  store.i64 [v10+0], v3 align 8",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const mir_idx[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.8, %x2.8",
		"0: B b1",
		"1: LDR v6.4, [v0,v1,sxtw*4+0].4",
		"1: STR v2.8, [v0,v1,uxtw*8+0].8",
		"1: MOV %x0.4, v6.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const ir_fp_idx[] = {
		"func $f global (i64 v1, i64 v2) -> f32 {",
		"b0:",
		"  v3 = shl.i64 v2, 3",
		"  v4 = add.i64 v1, v3",
		"  v5 = load.f64 [v4+0] align 8",
		"  v6 = fptrunc.f32.f64 v5",
		"  v7 = shl.i64 v2, 2",
		"  v8 = add.i64 v1, v7",
		"  store.f32 [v8+0], v6 align 4",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const mir_fp_idx[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: LDR_FP v4.8, [v0,v1*8+0].8",
		"1: FCVT v5.4, v4.8",
		"1: STR_FP v5.4, [v0,v1*4+0].4",
		"1: FMOV %v0.4, v5.4",
		"1: RET mask=16",
		NULL
	};
	static const char *const ir_alu[] = {
		"func $f global (i64 v1, i64 v2, i32 v3) -> i64 {",
		"b0:",
		"  v4 = shl.i64 v2, 3",
		"  v5 = add.i64 v1, v4",
		"  v6 = sext.i64.i32 v3",
		"  v7 = sub.i64 v5, v6",
		"  v8 = shl.i64 v2, 4",
		"  v9 = and.i64 v7, v8",
		"  v10 = mul.i64 v1, 9",
		"  v11 = add.i64 v9, v10",
		"  ret v11",
		"}",
		NULL
	};
	static const char *const mir_alu[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: MOV v2.4, %x2.4",
		"0: B b1",
		"1: ADD v4.8, v0.8, v1.8, lsl #3",
		"1: SUB v6.8, v4.8, v2.4, sxtw",
		"1: AND v8.8, v6.8, v1.8, lsl #4",
		"1: ADD v9.8, v0.8, v0.8, lsl #3",
		"1: ADD v10.8, v8.8, v9.8",
		"1: MOV %x0.8, v10.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const ir_load_sext_addr[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = load.i32 [v1+0] align 4",
		"  v4 = sext.i64.i32 v3",
		"  v5 = shl.i64 v4, 2",
		"  v6 = add.i64 v2, v5",
		"  v7 = load.i32 [v6+0] align 4",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const mir_load_sext_addr[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: LDR v2.4, [v0+0].4",
		"1: LDR v6.4, [v1,v2,sxtw*4+0].4",
		"1: MOV %x0.4, v6.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const ir_mul_const[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = mul.i32 v1, 3",
		"  v3 = mul.i32 v2, 5",
		"  v4 = mul.i32 v3, 7",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const mir_mul_const[] = {
		"0: MOV v0.4, %x0.4",
		"0: B b1",
		"1: ADD v1.4, v0.4, v0.4, lsl #1",
		"1: ADD v2.4, v1.4, v1.4, lsl #2",
		"1: LSL v4.4, v2.4, $3",
		"1: SUB v3.4, v4.4, v2.4",
		"1: MOV %x0.4, v3.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const ir_bad_scale[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = shl.i64 v2, 3",
		"  v4 = add.i64 v1, v3",
		"  v5 = load.i32 [v4+0] align 4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const mir_bad_scale[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: B b1",
		"1: LSL v2.8, v1.8, $3",
		"1: LDR v4.4, [v0,v2+0].4",
		"1: MOV %x0.4, v4.4",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	struct cg_func ac_func;
	struct zc_arena ac_arena;
	struct zc_vec insts;
	struct cg_operand mem;
	struct cg_inst *ci;
	int status;

	/* Indexed/extended integer load and store. */
	fixture_parse(&fx, ir_idx);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_ADDRESS;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			zc_buf_init(&actual);
			zc_buf_init(&expected);
			print_function(&actual, &fx.module, &fx.func);
			join_lines(&expected, mir_idx);
			zc_buf_putc(&expected, 0);
			compare_text("indexed/extended load+store", (const char *)actual.data, (const char *)expected.data);
			zc_buf_free(&actual);
			zc_buf_free(&expected);
		}
	}
	fixture_close(&fx);

	/* Scaled F64 and F32 loads/stores. */
	fixture_parse(&fx, ir_fp_idx);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_ADDRESS;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			zc_buf_init(&actual);
			zc_buf_init(&expected);
			print_function(&actual, &fx.module, &fx.func);
			join_lines(&expected, mir_fp_idx);
			zc_buf_putc(&expected, 0);
			compare_text("fp indexed load+store", (const char *)actual.data, (const char *)expected.data);
			zc_buf_free(&actual);
			zc_buf_free(&expected);
		}
	}
	fixture_close(&fx);

	/* Shifted/extended ALU + constant mul. */
	fixture_parse(&fx, ir_alu);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			zc_buf_init(&actual);
			zc_buf_init(&expected);
			print_function(&actual, &fx.module, &fx.func);
			join_lines(&expected, mir_alu);
			zc_buf_putc(&expected, 0);
			compare_text("shifted/extended alu", (const char *)actual.data, (const char *)expected.data);
			zc_buf_free(&actual);
			zc_buf_free(&expected);
		}
	}
	fixture_close(&fx);

	/* Load + sext folded into address keeps first load as 32-bit LDR. */
	fixture_parse(&fx, ir_load_sext_addr);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_ADDRESS;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			zc_buf_init(&actual);
			zc_buf_init(&expected);
			print_function(&actual, &fx.module, &fx.func);
			join_lines(&expected, mir_load_sext_addr);
			zc_buf_putc(&expected, 0);
			compare_text("load+sext address guard", (const char *)actual.data, (const char *)expected.data);
			zc_buf_free(&actual);
			zc_buf_free(&expected);
		}
	}
	fixture_close(&fx);

	/* Constant multiplication by 3, 5, 7 under fold-load pass. */
	fixture_parse(&fx, ir_mul_const);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_FOLD_LOAD;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			zc_buf_init(&actual);
			zc_buf_init(&expected);
			print_function(&actual, &fx.module, &fx.func);
			join_lines(&expected, mir_mul_const);
			zc_buf_putc(&expected, 0);
			compare_text("const mul 3,5,7", (const char *)actual.data, (const char *)expected.data);
			zc_buf_free(&actual);
			zc_buf_free(&expected);
		}
	}
	fixture_close(&fx);

	/* Scale mismatch (8-byte shift for 32-bit load) keeps LSL and uses unscaled [base, idx]. */
	fixture_parse(&fx, ir_bad_scale);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_ADDRESS;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = a64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			zc_buf_init(&actual);
			zc_buf_init(&expected);
			print_function(&actual, &fx.module, &fx.func);
			join_lines(&expected, mir_bad_scale);
			zc_buf_putc(&expected, 0);
			compare_text("address scale mismatch", (const char *)actual.data, (const char *)expected.data);
			zc_buf_free(&actual);
			zc_buf_free(&expected);
		}
	}
	fixture_close(&fx);

	/* Verifies a64_address_code materializes [base, index, sxtw*4] into one instruction. */
	zc_arena_init(&ac_arena, 4096);
	cg_func_init(&ac_func, &ac_arena, "ac");
	zc_vec_init(&insts, sizeof(struct cg_inst));
	mem = cg_opd_mem(A64_X0, A64_X1, 4, 0, 4);
	mem.u.mem.extend = CG_MEM_EXT_SXTW;
	a64_address_code(&ac_func, &insts, A64_X9, &mem);
	CHECK_U64(insts.count, 1);
	ci = (struct cg_inst *)zc_vec_at(&insts, 0);
	CHECK_U64(ci->opcode, A64_ADD);
	CHECK_U64(ci->operand_count, 4);
	CHECK_U64(ci->op[0].u.reg, A64_X9);
	CHECK_U64(ci->op[1].u.reg, A64_X0);
	CHECK_U64(ci->op[2].u.reg, A64_X1);
	CHECK_U64(ci->op[2].size, 4);
	CHECK_U64(ci->op[3].u.imm, 2);
	CHECK_U64(ci->op[3].size, CG_MEM_EXT_SXTW);
	zc_vec_free(&insts);
	zc_arena_free(&ac_arena);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_a64_lower_add_imm_and_reg();
	test_a64_lower_sub_negative_imm();
	test_a64_lower_logical_imm();
	test_a64_move_constant_rules();
	test_a64_lower_mul_div_rem();
	test_a64_lower_div_i8_extends();
	test_a64_lower_shift_i8_extends();
	test_a64_lower_icmp_value();
	test_a64_lower_icmp_fused_branch();
	test_a64_lower_icmp_i16_extends();
	test_a64_lower_sext_zext_trunc();
	test_a64_lower_load_store_sizes();
	test_a64_lower_large_offset();
	test_a64_lower_global_local_vs_got();
	test_a64_lower_call_direct();
	test_a64_lower_call_indirect();
	test_a64_lower_call_struct_args();
	test_a64_lower_call_hfa();
	test_a64_lower_call_indirect_arg_copy();
	test_a64_lower_return_indirect_x8();
	test_a64_lower_switch_table();
	test_a64_lower_switch_chain();
	test_a64_lower_memcpy_inline_and_call();
	test_a64_lower_alloca();
	test_a64_lower_vastart_vaarg_int();
	test_a64_lower_vastart_general_regs_only();
	test_a64_lower_vaarg_hfa();
	test_a64_lower_vaarg_passed_list();
	test_a64_lower_copy_const_branch();
	test_a64_lower_entry_params();
	test_a64_lower_call_stack_args();
	test_a64_lower_return_values();
	test_a64_lower_call_results();
	test_a64_lower_unary_and_constant_left();
	test_a64_lower_switch_shapes();
	test_a64_lower_block_sizes();
	test_a64_lower_call_big_copy();
	test_a64_lower_entry_stack_shapes();
	test_a64_lower_vaarg_shapes();
	test_a64_lower_vastart_zero_offsets();
	test_a64_lower_address_shapes();
	test_a64_lower_stacked_floats_and_pointers();
	test_a64_lower_constant_shapes();
	test_a64_lower_copy_pieces();
	test_a64_lower_switch_limits();
	test_a64_lower_narrow_shapes();
	test_a64_lower_asm();
	test_a64_lower_asm_register_variable();
	test_a64_lower_asm_no_register();
	test_a64_uses_per_class_limit();
	test_a64_class_tables();
	test_a64_operand_info_every_opcode();
	test_a64_successors();
	test_a64_lower_floating_operations();
	test_a64_lower_c17_operations();
	test_a64_lower_frameaddr();
	test_a64_lower_retaddr();
	test_a64_lower_mulh();
	test_a64_lower_wide_copy();
	test_a64_lower_drop_extend();
	test_a64_lower_load_extend_fusion();
	test_a64_lower_test_branch();
	test_a64_lower_address_and_alu();
	{
		static const char *const rotl_ir[] = {
			"func $rot global (i32 v1, i32 v2, i64 v3) -> i64 {",
			"b0:",
			"  v4 = rotl.i32 v1, 7",
			"  v5 = rotl.i32 v4, v2",
			"  v6 = zext.i64.i32 v5",
			"  v7 = rotl.i64 v3, 25",
			"  v8 = add.i64 v6, v7",
			"  ret v8",
			"}",
			NULL
		};
		static const char *const rotl_expected[] = {
			"0: MOV v0.4, %x0.4",
			"0: MOV v1.4, %x1.4",
			"0: MOV v2.8, %x2.8",
			"0: B b1",
			"1: ROR v3.4, v0.4, $25",
			"1: NEG v8.4, v1.4",
			"1: ROR v4.4, v3.4, v8.4",
			"1: UXTW v5.8, v4.4",
			"1: ROR v6.8, v2.8, $39",
			"1: ADD v7.8, v5.8, v6.8",
			"1: MOV %x0.8, v7.8",
			"1: RET mask=1",
			NULL
		};

		expect_function("rotate left", rotl_ir, "rot", rotl_expected);
	}
	test_a64_every_ir_opcode_covered();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_isel");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
