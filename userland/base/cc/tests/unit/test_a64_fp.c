/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of arm64 floating point.
 *
 * Every function is written as IR text, lowered, and its machine code is
 * printed one instruction per line as "block: OPCODE operands" and compared
 * with a text written by hand from the rules of the A64 instructions and
 * the calling convention: operands are written destination first; "vN" is
 * virtual register N (the registers of the IR function that are not long
 * doubles come first, in order, then the temporaries the selection makes),
 * "%name" a physical register, ".N" the width of the access in bytes, "sN" a
 * frame slot (a long double register of the IR function has one, numbered
 * after the slots of the function in register order) and "$name" a symbol.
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

/* Returns the register class a virtual register must have at an operand of an instruction: 0 for general, 1 for V, or -1 when the instruction does not fix it. */
static int
expected_class(
	const struct cg_inst *inst,
	unsigned position)
{
	switch (inst->opcode) {
	case A64_FMOV:
	case A64_FMOV_ZERO:
	case A64_FADD:
	case A64_FSUB:
	case A64_FMUL:
	case A64_FDIV:
	case A64_FNEG:
	case A64_FCMP:
	case A64_FCVT:
		return 1;

	case A64_FMOV_FROM_GPR:
	case A64_SCVTF:
	case A64_UCVTF:
		return position == 0 ? 1 : 0;

	case A64_FMOV_TO_GPR:
	case A64_FCVTZS:
	case A64_FCVTZU:
		return position == 0 ? 0 : 1;

	case A64_LDR_FP:
	case A64_STR_FP:
		return position == 0 ? 1 : 0;

	default:
		return 0;
	}
}

/* Checks that every virtual register is of the class its instruction needs: a V register for a floating value and a general register for an integer, a status, a bit pattern or an address. */
static void
check_register_classes(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	int wanted;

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
				/* A register operand is of the class the opcode fixes. */
				if (inst->op[position].kind == CG_OPD_REG && inst->op[position].u.reg >= CG_VREG_BASE) {
					wanted = expected_class(inst, position);
					CHECK_I64((int)cg_vreg_class(func, inst->op[position].u.reg), wanted);
				}

				/* The base of a memory operand is always a general register. */
				if (inst->op[position].kind == CG_OPD_MEM && inst->op[position].u.mem.slot < 0 && inst->op[position].u.mem.base >= CG_VREG_BASE)
					CHECK_I64((int)cg_vreg_class(func, inst->op[position].u.mem.base), 0);
			}
		}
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
	check_register_classes(&fx->func);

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


/*
 * Checks a64 fp const zero and bits: positive zero is fmov from the zero
 * register; every other constant is the bits of the object made in a general
 * register (the cheapest move for that bit pattern) and moved across; a float
 * is the low 32 bits and uses w, a double all 64 and uses x.
 */
static void
test_a64_fp_const_zero_and_bits(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.f32 0x00000000",
		"  v2 = const.f64 0x0000000000000000",
		"  v3 = const.f32 0x3f800000",
		"  v4 = const.f64 0x3ff0000000000000",
		"  v5 = const.f64 0x8000000000000000",
		"  v6 = const.f32 0x80000000",
		"  v7 = const.f64 0x7ff8000000000000",
		"  v8 = const.f64 0x0000000080000000",
		"  v9 = const.f64 0x400921fb54442d18",
		"  v10 = const.f32 0xffffffff",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: FMOV_ZERO v0.4",
		"1: FMOV_ZERO v1.8",
		"1: MOVZ v10.4, $16256, $16",
		"1: FMOV_FROM_GPR v2.4, v10.4",
		"1: MOVZ v11.8, $16368, $48",
		"1: FMOV_FROM_GPR v3.8, v11.8",
		"1: MOVZ v12.8, $32768, $48",
		"1: FMOV_FROM_GPR v4.8, v12.8",
		"1: MOVZ v13.4, $32768, $16",
		"1: FMOV_FROM_GPR v5.4, v13.4",
		"1: MOVZ v14.8, $32760, $48",
		"1: FMOV_FROM_GPR v6.8, v14.8",
		"1: MOVZ v15.8, $32768, $16",
		"1: FMOV_FROM_GPR v7.8, v15.8",
		"1: MOVZ v16.8, $11544, $0",
		"1: MOVK v16.8, $21572, $16",
		"1: MOVK v16.8, $8699, $32",
		"1: MOVK v16.8, $16393, $48",
		"1: FMOV_FROM_GPR v8.8, v16.8",
		"1: MOVN v17.4, $0, $0",
		"1: FMOV_FROM_GPR v9.4, v17.4",
		"1: RET mask=0",
		NULL
	};

	/* 1.0f is 0x3f80 in the upper halfword (16256), 1.0 is 0x3ff0 in the top one (16368), a sign bit alone is 0x8000 (32768) in its halfword, and a quiet NaN's top halfword is 0x7ff8 (32760). Pi has four nonzero halfwords, so one move and three keeps; all ones is a move of the inverse, zero. */
	expect_function("const", ir, "f", expected);
}

/* Checks a64 fp arith: each operation is the instruction of its own in the width of the type, with the operands in the order written, so that a difference or a quotient has them the right way round. */
static void
test_a64_fp_arith(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f32 v2, f64 v3, f64 v4) -> f64 {",
		"b0:",
		"  v5 = fadd.f32 v1, v2",
		"  v6 = fsub.f32 v1, v2",
		"  v7 = fmul.f32 v5, v6",
		"  v8 = fdiv.f32 v7, v1",
		"  v9 = fadd.f64 v3, v4",
		"  v10 = fsub.f64 v4, v3",
		"  v11 = fmul.f64 v9, v10",
		"  v12 = fdiv.f64 v11, v3",
		"  v13 = fadd.f64 v3, v3",
		"  ret v12",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMOV v0.4, %v0.4",
		"0: FMOV v1.4, %v1.4",
		"0: FMOV v2.8, %v2.8",
		"0: FMOV v3.8, %v3.8",
		"0: B b1",
		"1: FADD v4.4, v0.4, v1.4",
		"1: FSUB v5.4, v0.4, v1.4",
		"1: FMUL v6.4, v4.4, v5.4",
		"1: FDIV v7.4, v6.4, v0.4",
		"1: FADD v8.8, v2.8, v3.8",
		"1: FSUB v9.8, v3.8, v2.8",
		"1: FMUL v10.8, v8.8, v9.8",
		"1: FDIV v11.8, v10.8, v2.8",
		"1: FADD v12.8, v2.8, v2.8",
		"1: FMOV %v0.8, v11.8",
		"1: RET mask=16",
		NULL
	};

	/* The first four values come in s0, s1, d2, d3 (the V registers v0 to v3); the result of IR register 12 is returned in v0. */
	expect_function("arith", ir, "f", expected);
}

/* Checks a64 fp neg: a negation is fneg of the width of the type, whose sign bit it flips whatever the value is. */
static void
test_a64_fp_neg(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f64 v2) -> void {",
		"b0:",
		"  v3 = fneg.f32 v1",
		"  v4 = fneg.f64 v2",
		"  v5 = fneg.f64 v4",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMOV v0.4, %v0.4",
		"0: FMOV v1.8, %v1.8",
		"0: B b1",
		"1: FNEG v2.4, v0.4",
		"1: FNEG v3.8, v1.8",
		"1: FNEG v4.8, v3.8",
		"1: RET mask=0",
		NULL
	};

	expect_function("neg", ir, "f", expected);
}

/*
 * Checks a64 fp compare conditions: a comparison is fcmp and one cset whose
 * condition reads the flags that fcmp sets: NZCV is 0110 for equal, 1000 for
 * less, 0010 for greater and 0011 for unordered.  EQ (Z set) is only equal;
 * NE (Z clear) is less, greater and unordered; MI (N set) is only less; LS
 * (C clear or Z set) is less and equal; GT (Z clear and N equal to V) is only
 * greater; GE (N equal to V) is greater and equal.  Only not-equal is true of
 * an unordered pair, which is what the IR asks.
 */
static void
test_a64_fp_compare_conditions(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f64 v2, f32 v3, f32 v4) -> void {",
		"b0:",
		"  v5 = fcmp.feq.f64 v1, v2",
		"  v6 = fcmp.fne.f64 v1, v2",
		"  v7 = fcmp.flt.f64 v1, v2",
		"  v8 = fcmp.fle.f64 v1, v2",
		"  v9 = fcmp.fgt.f64 v1, v2",
		"  v10 = fcmp.fge.f64 v1, v2",
		"  v11 = fcmp.feq.f32 v3, v4",
		"  v12 = fcmp.fne.f32 v3, v4",
		"  v13 = fcmp.flt.f32 v3, v4",
		"  v14 = fcmp.fle.f32 v3, v4",
		"  v15 = fcmp.fgt.f32 v3, v4",
		"  v16 = fcmp.fge.f32 v3, v4",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMOV v0.8, %v0.8",
		"0: FMOV v1.8, %v1.8",
		"0: FMOV v2.4, %v2.4",
		"0: FMOV v3.4, %v3.4",
		"0: B b1",
		"1: FCMP v0.8, v1.8",
		"1: CSET v4.4, eq",
		"1: FCMP v0.8, v1.8",
		"1: CSET v5.4, ne",
		"1: FCMP v0.8, v1.8",
		"1: CSET v6.4, mi",
		"1: FCMP v0.8, v1.8",
		"1: CSET v7.4, ls",
		"1: FCMP v0.8, v1.8",
		"1: CSET v8.4, gt",
		"1: FCMP v0.8, v1.8",
		"1: CSET v9.4, ge",
		"1: FCMP v2.4, v3.4",
		"1: CSET v10.4, eq",
		"1: FCMP v2.4, v3.4",
		"1: CSET v11.4, ne",
		"1: FCMP v2.4, v3.4",
		"1: CSET v12.4, mi",
		"1: FCMP v2.4, v3.4",
		"1: CSET v13.4, ls",
		"1: FCMP v2.4, v3.4",
		"1: CSET v14.4, gt",
		"1: FCMP v2.4, v3.4",
		"1: CSET v15.4, ge",
		"1: RET mask=0",
		NULL
	};

	expect_function("conditions", ir, "f", expected);
}

/* Checks a64 fp compare fused branch: a comparison whose only use is the branch after it becomes fcmp, the conditional branch and the jump; one used twice or through a copy keeps its value and the branch tests it. */
static void
test_a64_fp_compare_fused_branch(void)
{
	static const char *const names[6][2] = {
		{ "feq", "eq" }, { "fne", "ne" }, { "flt", "mi" }, { "fle", "ls" }, { "fgt", "gt" }, { "fge", "ge" }
	};
	static const char *const ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.flt.f64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  v4 = fcmp.feq.f64 v1, v2",
		"  v5 = copy.i32 v4",
		"  cbr v5, b1, b3",
		"b3:",
		"  v6 = fcmp.fne.f64 v1, v2",
		"  cbr v6, b1, b4",
		"b4:",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMOV v0.8, %v0.8",
		"0: FMOV v1.8, %v1.8",
		"0: B b1",
		"1: FCMP v0.8, v1.8",
		"1: BCOND mi, b2",
		"1: B b3",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: FCMP v0.8, v1.8",
		"3: CSET v3.4, eq",
		"3: MOV v4.4, v3.4",
		"3: CBNZ v4.4, b2",
		"3: B b4",
		"4: FCMP v0.8, v1.8",
		"4: CSET v5.4, ne",
		"4: CBNZ v5.4, b2",
		"4: B b5",
		"5: MOV %x0.4, v5.4",
		"5: RET mask=1",
		NULL
	};
	static const char *const float_expected_tail[] = {
		"0: FMOV v0.4, %v0.4",
		"0: FMOV v1.4, %v1.4",
		"0: B b1",
		NULL
	};
	char compare_line[64];
	char branch_line[64];
	char case_name[32];
	const char *case_ir[10];
	const char *case_expected[11];
	unsigned number;

	/* The shape: the first two comparisons fuse, the third's result is read by a copy and the last is read by the branch and the return. */
	expect_function("fused shape", ir, "f", expected);

	/* Each condition of float comparisons fuses into the branch of its own condition. */
	for (number = 0;
	     number < 6;
	     number++) {
		sprintf(compare_line, "  v3 = fcmp.%s.f32 v1, v2", names[number][0]);
		sprintf(branch_line, "1: BCOND %s, b2", names[number][1]);
		sprintf(case_name, "fused %s", names[number][0]);
		case_ir[0] = "func $f global (f32 v1, f32 v2) -> i32 {";
		case_ir[1] = "b0:";
		case_ir[2] = compare_line;
		case_ir[3] = "  cbr v3, b1, b2";
		case_ir[4] = "b1:";
		case_ir[5] = "  ret 1";
		case_ir[6] = "b2:";
		case_ir[7] = "  ret 0";
		case_ir[8] = "}";
		case_ir[9] = NULL;
		case_expected[0] = float_expected_tail[0];
		case_expected[1] = float_expected_tail[1];
		case_expected[2] = float_expected_tail[2];
		case_expected[3] = "1: FCMP v0.4, v1.4";
		case_expected[4] = branch_line;
		case_expected[5] = "1: B b3";
		case_expected[6] = "2: MOVZ %x0.4, $1, $0";
		case_expected[7] = "2: RET mask=1";
		case_expected[8] = "3: MOVZ %x0.4, $0, $0";
		case_expected[9] = "3: RET mask=1";
		case_expected[10] = NULL;
		expect_function(case_name, case_ir, "f", case_expected);
	}
}

/* Checks a64 fp int conversions: an integer becomes a float or double by scvtf or ucvtf of the w or x register (a byte or halfword is extended first, by sign or by zero, because its upper bits are undefined), and a float or double becomes an integer by fcvtzs or fcvtzu into a w register for a width up to 32 and an x register for 64. */
static void
test_a64_fp_int_conversions(void)
{
	static const char *const to_float_ir[] = {
		"func $f global (i8 v1, i16 v2, i32 v3, i64 v4) -> void {",
		"b0:",
		"  v5 = sitofp.f64.i8 v1",
		"  v6 = sitofp.f64.i16 v2",
		"  v7 = sitofp.f64.i32 v3",
		"  v8 = sitofp.f64.i64 v4",
		"  v9 = sitofp.f32.i32 v3",
		"  v10 = sitofp.f32.i64 v4",
		"  v11 = uitofp.f64.i8 v1",
		"  v12 = uitofp.f64.i16 v2",
		"  v13 = uitofp.f64.i32 v3",
		"  v14 = uitofp.f32.i64 v4",
		"  v15 = uitofp.f32.i32 v3",
		"  ret",
		"}",
		NULL
	};
	static const char *const to_float_expected[] = {
		"0: MOV v0.4, %x0.4",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.4, %x2.4",
		"0: MOV v3.8, %x3.8",
		"0: B b1",
		"1: SXTB v15.4, v0.4",
		"1: SCVTF v4.8, v15.4",
		"1: SXTH v16.4, v1.4",
		"1: SCVTF v5.8, v16.4",
		"1: SCVTF v6.8, v2.4",
		"1: SCVTF v7.8, v3.8",
		"1: SCVTF v8.4, v2.4",
		"1: SCVTF v9.4, v3.8",
		"1: UXTB v17.4, v0.4",
		"1: UCVTF v10.8, v17.4",
		"1: UXTH v18.4, v1.4",
		"1: UCVTF v11.8, v18.4",
		"1: UCVTF v12.8, v2.4",
		"1: UCVTF v13.4, v3.8",
		"1: UCVTF v14.4, v2.4",
		"1: RET mask=0",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $h global () -> void {",
		"b0:",
		"  v1 = sitofp.f64.i32 7",
		"  v2 = sitofp.f32.i8 -1",
		"  v3 = uitofp.f64.i8 -1",
		"  ret",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: B b1",
		"1: MOVZ v3.4, $7, $0",
		"1: SCVTF v0.8, v3.4",
		"1: MOVZ v4.4, $255, $0",
		"1: SXTB v5.4, v4.4",
		"1: SCVTF v1.4, v5.4",
		"1: MOVZ v6.4, $255, $0",
		"1: UXTB v7.4, v6.4",
		"1: UCVTF v2.8, v7.4",
		"1: RET mask=0",
		NULL
	};
	static const char *const to_integer_ir[] = {
		"func $g global (f32 v1, f64 v2) -> void {",
		"b0:",
		"  v3 = fptosi.i8.f32 v1",
		"  v4 = fptosi.i16.f64 v2",
		"  v5 = fptosi.i32.f32 v1",
		"  v6 = fptosi.i64.f64 v2",
		"  v7 = fptoui.i8.f64 v2",
		"  v8 = fptoui.i32.f64 v2",
		"  v9 = fptoui.i64.f32 v1",
		"  v10 = fptoui.i16.f32 v1",
		"  ret",
		"}",
		NULL
	};
	static const char *const to_integer_expected[] = {
		"0: FMOV v0.4, %v0.4",
		"0: FMOV v1.8, %v1.8",
		"0: B b1",
		"1: FCVTZS v2.4, v0.4",
		"1: FCVTZS v3.4, v1.8",
		"1: FCVTZS v4.4, v0.4",
		"1: FCVTZS v5.8, v1.8",
		"1: FCVTZU v6.4, v1.8",
		"1: FCVTZU v7.4, v1.8",
		"1: FCVTZU v8.8, v0.4",
		"1: FCVTZU v9.4, v0.4",
		"1: RET mask=0",
		NULL
	};

	/* The extension of a narrow source is a new register each time; the conversions of 32 and 64 bit sources read the argument register as w or x. */
	expect_function("to float", to_float_ir, "f", to_float_expected);

	/* A constant source is made in a register first, and a byte constant is extended like a register. */
	expect_function("constant source", constant_ir, "h", constant_expected);

	/* The width of the result register is that of the integer type, a w register up to 32 bits. */
	expect_function("to integer", to_integer_ir, "g", to_integer_expected);
}

/* Checks a64 fp resize: a float widens to a double and a double narrows to a float by fcvt with the widths of the two types. */
static void
test_a64_fp_resize(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f64 v2) -> void {",
		"b0:",
		"  v3 = fpext.f64.f32 v1",
		"  v4 = fptrunc.f32.f64 v2",
		"  v5 = fptrunc.f32.f64 v3",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMOV v0.4, %v0.4",
		"0: FMOV v1.8, %v1.8",
		"0: B b1",
		"1: FCVT v2.8, v0.4",
		"1: FCVT v3.4, v1.8",
		"1: FCVT v4.4, v2.8",
		"1: RET mask=0",
		NULL
	};

	expect_function("resize", ir, "f", expected);
}

/* Checks a64 fp copy load store: a copy is fmov, a load or store is ldr or str of a V register of the width of the type with the address rules of integers (a displacement the access cannot hold is added first, a slot address used once is folded). */
static void
test_a64_fp_copy_load_store(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, f64 v2, f32 v3) -> void {",
		"  slot s0 size 16 align 8 local",
		"b0:",
		"  v4 = load.f64 [v1+8] align 8",
		"  v5 = load.f32 [v1+4] align 4",
		"  store.f64 [v1+16], v2 align 8",
		"  store.f32 [v1+24], v3 align 4",
		"  v6 = copy.f64 v4",
		"  v7 = copy.f32 v5",
		"  v8 = slotaddr s0",
		"  v9 = load.f64 [v8+8] align 8",
		"  v10 = load.f64 [v1+40000] align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: FMOV v1.8, %v0.8",
		"0: FMOV v2.4, %v1.4",
		"0: B b1",
		"1: LDR_FP v3.8, [v0+8].8",
		"1: LDR_FP v4.4, [v0+4].4",
		"1: STR_FP v1.8, [v0+16].8",
		"1: STR_FP v2.4, [v0+24].4",
		"1: FMOV v5.8, v3.8",
		"1: FMOV v6.4, v4.4",
		"1: LDR_FP v8.8, [s0+8].8",
		"1: MOVZ v11.8, $40000, $0",
		"1: ADD v10.8, v0.8, v11.8",
		"1: LDR_FP v9.8, [v10+0].8",
		"1: RET mask=0",
		NULL
	};

	/* 40000 is 5000 words, past the 4095 an access holds, and is neither an add immediate nor a shifted one. */
	expect_function("copy load store", ir, "f", expected);
}

/* Checks a64 f128 arith calls: each operation loads its operands whole into q0 and q1 in the order written (the left one in q0, which a difference and a quotient need), calls the helper of its own and stores q0 into the result's slot. */
static void
test_a64_f128_arith_calls(void)
{
	static const char *const ir[] = {
		"func $f global (f128 v1, f128 v2) -> void {",
		"b0:",
		"  v3 = fadd.f128 v1, v2",
		"  v4 = fsub.f128 v1, v2",
		"  v5 = fmul.f128 v3, v4",
		"  v6 = fdiv.f128 v5, v1",
		"  v7 = fsub.f128 v2, v1",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STR_FP %v0.16, [s0+0].16",
		"0: STR_FP %v1.16, [s1+0].16",
		"0: B b1",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: LDR_FP %v1.16, [s1+0].16",
		"1: BL $__addtf3 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s2+0].16",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: LDR_FP %v1.16, [s1+0].16",
		"1: BL $__subtf3 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s3+0].16",
		"1: LDR_FP %v0.16, [s2+0].16",
		"1: LDR_FP %v1.16, [s3+0].16",
		"1: BL $__multf3 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s4+0].16",
		"1: LDR_FP %v0.16, [s4+0].16",
		"1: LDR_FP %v1.16, [s0+0].16",
		"1: BL $__divtf3 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s5+0].16",
		"1: LDR_FP %v0.16, [s1+0].16",
		"1: LDR_FP %v1.16, [s0+0].16",
		"1: BL $__subtf3 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s6+0].16",
		"1: RET mask=0",
		NULL
	};

	/* The five long double registers after the two parameters have slots s2 to s6, and the call reads q0 and q1 (fpr mask 3). */
	expect_function("f128 arith", ir, "f", expected);
}

/* Checks a64 f128 compare helpers: each condition calls its helper and tests the status in w0 against zero by the condition of its own (the helper's return convention makes an unordered pair false for every condition but not-equal), as a value or fused with the branch. */
static void
test_a64_f128_compare_helpers(void)
{
	static const char *const ir[] = {
		"func $f global (f128 v1, f128 v2) -> void {",
		"b0:",
		"  v3 = fcmp.feq.f128 v1, v2",
		"  v4 = fcmp.fne.f128 v1, v2",
		"  v5 = fcmp.flt.f128 v1, v2",
		"  v6 = fcmp.fle.f128 v1, v2",
		"  v7 = fcmp.fgt.f128 v1, v2",
		"  v8 = fcmp.fge.f128 v1, v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STR_FP %v0.16, [s0+0].16",
		"0: STR_FP %v1.16, [s1+0].16",
		"0: B b1",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: LDR_FP %v1.16, [s1+0].16",
		"1: BL $__eqtf2 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: MOV v6.4, %x0.4",
		"1: CMP v6.4, $0",
		"1: CSET v0.4, eq",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: LDR_FP %v1.16, [s1+0].16",
		"1: BL $__netf2 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: MOV v7.4, %x0.4",
		"1: CMP v7.4, $0",
		"1: CSET v1.4, ne",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: LDR_FP %v1.16, [s1+0].16",
		"1: BL $__lttf2 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: MOV v8.4, %x0.4",
		"1: CMP v8.4, $0",
		"1: CSET v2.4, lt",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: LDR_FP %v1.16, [s1+0].16",
		"1: BL $__letf2 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: MOV v9.4, %x0.4",
		"1: CMP v9.4, $0",
		"1: CSET v3.4, le",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: LDR_FP %v1.16, [s1+0].16",
		"1: BL $__gttf2 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: MOV v10.4, %x0.4",
		"1: CMP v10.4, $0",
		"1: CSET v4.4, gt",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: LDR_FP %v1.16, [s1+0].16",
		"1: BL $__getf2 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: MOV v11.4, %x0.4",
		"1: CMP v11.4, $0",
		"1: CSET v5.4, ge",
		"1: RET mask=0",
		NULL
	};
	static const char *const fused_ir[] = {
		"func $g global (f128 v1, f128 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fle.f128 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const fused_expected[] = {
		"0: STR_FP %v0.16, [s0+0].16",
		"0: STR_FP %v1.16, [s1+0].16",
		"0: B b1",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: LDR_FP %v1.16, [s1+0].16",
		"1: BL $__letf2 call, {gpr=0 fpr=3 x8=0 stack=0}",
		"1: MOV v1.4, %x0.4",
		"1: CMP v1.4, $0",
		"1: BCOND le, b2",
		"1: B b3",
		"2: MOVZ %x0.4, $1, $0",
		"2: RET mask=1",
		"3: MOVZ %x0.4, $0, $0",
		"3: RET mask=1",
		NULL
	};

	/* The six IR conditions call the six helpers in order; the status temporaries come after the six results. */
	expect_function("f128 compare", ir, "f", expected);

	/* A comparison whose only use is the branch after it becomes the helper call, the test of its status and the branch. */
	expect_function("f128 compare fused", fused_ir, "g", fused_expected);
}

/* Checks a64 f128 negate sign bit: a negation copies the sixteen bytes and exclusive-ors bit 63 of the upper eight, which is bit 127 of the format, with no call. */
static void
test_a64_f128_negate_sign_bit(void)
{
	static const char *const ir[] = {
		"func $f global (f128 v1) -> void {",
		"b0:",
		"  v2 = fneg.f128 v1",
		"  v3 = fneg.f128 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: STR_FP %v0.16, [s0+0].16",
		"0: B b1",
		"1: LDR v0.8, [s0+0].8",
		"1: STR v0.8, [s1+0].8",
		"1: LDR v0.8, [s0+8].8",
		"1: STR v0.8, [s1+8].8",
		"1: LDR v1.8, [s1+8].8",
		"1: EOR v1.8, v1.8, $-9223372036854775808",
		"1: STR v1.8, [s1+8].8",
		"1: LDR v2.8, [s1+0].8",
		"1: STR v2.8, [s2+0].8",
		"1: LDR v2.8, [s1+8].8",
		"1: STR v2.8, [s2+8].8",
		"1: LDR v3.8, [s2+8].8",
		"1: EOR v3.8, v3.8, $-9223372036854775808",
		"1: STR v3.8, [s2+8].8",
		"1: RET mask=0",
		NULL
	};

	/* The immediate is 0x8000000000000000 as a signed number: one bit, which a bitmask immediate holds. */
	expect_function("f128 negate", ir, "f", expected);
}

/* Checks a64 f128 conversions: a float or double widens through v0, an integer through w0 or x0 (a byte or halfword extended by sign or by zero, a constant made in place), and the narrowing and integer conversions take q0 and return in v0, w0 or x0 by the width of the type. */
static void
test_a64_f128_conversions(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f64 v2, i8 v3, i16 v4, i32 v5, i64 v6) -> void {",
		"b0:",
		"  v7 = fpext.f128.f32 v1",
		"  v8 = fpext.f128.f64 v2",
		"  v9 = sitofp.f128.i8 v3",
		"  v10 = sitofp.f128.i16 v4",
		"  v11 = sitofp.f128.i32 v5",
		"  v12 = sitofp.f128.i64 v6",
		"  v13 = uitofp.f128.i8 v3",
		"  v14 = uitofp.f128.i16 v4",
		"  v15 = uitofp.f128.i32 v5",
		"  v16 = uitofp.f128.i64 v6",
		"  v17 = fptrunc.f32.f128 v7",
		"  v18 = fptrunc.f64.f128 v8",
		"  v19 = fptosi.i8.f128 v9",
		"  v20 = fptosi.i32.f128 v9",
		"  v21 = fptosi.i64.f128 v9",
		"  v22 = fptoui.i16.f128 v9",
		"  v23 = fptoui.i64.f128 v9",
		"  v24 = sitofp.f128.i32 -5",
		"  v25 = sitofp.f128.i8 -56",
		"  v26 = uitofp.f128.i8 -56",
		"  v27 = sitofp.f128.i64 0x100000000",
		"  v28 = uitofp.f128.i32 7",
		"  v29 = sitofp.f128.i16 -2",
		"  v30 = sitofp.f128.i8 5",
		"  v31 = sitofp.f128.i16 5",
		"  v32 = uitofp.f128.i64 -1",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMOV v0.4, %v0.4",
		"0: FMOV v1.8, %v1.8",
		"0: MOV v2.4, %x0.4",
		"0: MOV v3.4, %x1.4",
		"0: MOV v4.4, %x2.4",
		"0: MOV v5.8, %x3.8",
		"0: B b1",
		"1: FMOV %v0.4, v0.4",
		"1: BL $__extendsftf2 call, {gpr=0 fpr=1 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s0+0].16",
		"1: FMOV %v0.8, v1.8",
		"1: BL $__extenddftf2 call, {gpr=0 fpr=1 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s1+0].16",
		"1: SXTB %x0.4, v2.4",
		"1: BL $__floatsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s2+0].16",
		"1: SXTH %x0.4, v3.4",
		"1: BL $__floatsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s3+0].16",
		"1: MOV %x0.4, v4.4",
		"1: BL $__floatsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s4+0].16",
		"1: MOV %x0.8, v5.8",
		"1: BL $__floatditf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s5+0].16",
		"1: UXTB %x0.4, v2.4",
		"1: BL $__floatunsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s6+0].16",
		"1: UXTH %x0.4, v3.4",
		"1: BL $__floatunsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s7+0].16",
		"1: MOV %x0.4, v4.4",
		"1: BL $__floatunsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s8+0].16",
		"1: MOV %x0.8, v5.8",
		"1: BL $__floatunditf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s9+0].16",
		"1: LDR_FP %v0.16, [s0+0].16",
		"1: BL $__trunctfsf2 call, {gpr=0 fpr=1 x8=0 stack=0}",
		"1: FMOV v6.4, %v0.4",
		"1: LDR_FP %v0.16, [s1+0].16",
		"1: BL $__trunctfdf2 call, {gpr=0 fpr=1 x8=0 stack=0}",
		"1: FMOV v7.8, %v0.8",
		"1: LDR_FP %v0.16, [s2+0].16",
		"1: BL $__fixtfsi call, {gpr=0 fpr=1 x8=0 stack=0}",
		"1: MOV v8.4, %x0.4",
		"1: LDR_FP %v0.16, [s2+0].16",
		"1: BL $__fixtfsi call, {gpr=0 fpr=1 x8=0 stack=0}",
		"1: MOV v9.4, %x0.4",
		"1: LDR_FP %v0.16, [s2+0].16",
		"1: BL $__fixtfdi call, {gpr=0 fpr=1 x8=0 stack=0}",
		"1: MOV v10.8, %x0.8",
		"1: LDR_FP %v0.16, [s2+0].16",
		"1: BL $__fixunstfsi call, {gpr=0 fpr=1 x8=0 stack=0}",
		"1: MOV v11.4, %x0.4",
		"1: LDR_FP %v0.16, [s2+0].16",
		"1: BL $__fixunstfdi call, {gpr=0 fpr=1 x8=0 stack=0}",
		"1: MOV v12.8, %x0.8",
		"1: MOVN %x0.4, $4, $0",
		"1: BL $__floatsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s10+0].16",
		"1: MOVN %x0.4, $55, $0",
		"1: BL $__floatsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s11+0].16",
		"1: MOVZ %x0.4, $200, $0",
		"1: BL $__floatunsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s12+0].16",
		"1: MOVZ %x0.8, $1, $32",
		"1: BL $__floatditf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s13+0].16",
		"1: MOVZ %x0.4, $7, $0",
		"1: BL $__floatunsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s14+0].16",
		"1: MOVN %x0.4, $1, $0",
		"1: BL $__floatsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s15+0].16",
		"1: MOVZ %x0.4, $5, $0",
		"1: BL $__floatsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s16+0].16",
		"1: MOVZ %x0.4, $5, $0",
		"1: BL $__floatsitf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s17+0].16",
		"1: MOVN %x0.8, $0, $0",
		"1: BL $__floatunditf call, {gpr=1 fpr=0 x8=0 stack=0}",
		"1: STR_FP %v0.16, [s18+0].16",
		"1: RET mask=0",
		NULL
	};

	/* -5 is 0xfffffffb, the inverse of 4; the byte -56 is 0xc8 (200) and sign-extended to 32 bits is 0xffffffc8, the inverse of 0x37 (55); the halfword -2 is 0xfffe and sign-extended 0xfffffffe, the inverse of 1; a positive byte or halfword keeps its value; a 64-bit constant keeps all its bits (0x100000000 is the halfword 1 at bit 32, and -1 is the inverse of 0). The nineteen long double registers hold slots s0 to s18 in the order of their registers (s0 is v7, s2 is v9). */
	expect_function("f128 conversions", ir, "f", expected);
}

/* Checks a64 f128 constant store: a constant is stored as the lower eight bytes first and the upper after (little endian), each made in a register by the move rules and a zero word stored from the zero register. */
static void
test_a64_f128_constant_store(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.f128 0x3fff000000000000:0x0000000000000000",
		"  v2 = const.f128 0xc000000000000000:0x0000000000000000",
		"  v3 = const.f128 0x4000800000000000:0x0000000000000000",
		"  v4 = const.f128 0x0000000000000000:0xffffffffffffffff",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: STR %xzr.8, [s0+0].8",
		"1: MOVZ v0.8, $16383, $48",
		"1: STR v0.8, [s0+8].8",
		"1: STR %xzr.8, [s1+0].8",
		"1: MOVZ v1.8, $49152, $48",
		"1: STR v1.8, [s1+8].8",
		"1: STR %xzr.8, [s2+0].8",
		"1: MOVZ v2.8, $32768, $32",
		"1: MOVK v2.8, $16384, $48",
		"1: STR v2.8, [s2+8].8",
		"1: MOVN v3.8, $0, $0",
		"1: STR v3.8, [s3+0].8",
		"1: STR %xzr.8, [s3+8].8",
		"1: RET mask=0",
		NULL
	};

	/* 1.0 in binary128 is sign 0, exponent 16383 (0x3fff) and a zero fraction, so the upper word is 0x3fff000000000000 (the halfword 16383 at bit 48) and the lower is zero. -2.0 is sign 1 and exponent 16384: 0xc000 (49152) at bit 48. 3.0 is exponent 16384 with the top fraction bit set: 0x4000 at bit 48 and 0x8000 at bit 32, two nonzero halfwords. */
	expect_function("f128 constants", ir, "f", expected);
}

/* Checks a64 f128 copy load store: a copy is two eight-byte moves through a general register, and a load or a store moves the sixteen bytes between the slot and the memory the same way, with the address rules of integers. */
static void
test_a64_f128_copy_load_store(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, f128 v2) -> void {",
		"b0:",
		"  v3 = copy.f128 v2",
		"  v4 = load.f128 [v1+16] align 16",
		"  store.f128 [v1+0], v4 align 16",
		"  store.f128 [v1+32], v3 align 16",
		"  v5 = load.f128 [v1+260] align 16",
		"  store.f128 [v1+260], v5 align 16",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: STR_FP %v0.16, [s0+0].16",
		"0: B b1",
		"1: LDR v1.8, [s0+0].8",
		"1: STR v1.8, [s1+0].8",
		"1: LDR v1.8, [s0+8].8",
		"1: STR v1.8, [s1+8].8",
		"1: LDR v2.8, [v0+16].8",
		"1: STR v2.8, [s2+0].8",
		"1: LDR v2.8, [v0+24].8",
		"1: STR v2.8, [s2+8].8",
		"1: LDR v3.8, [s2+0].8",
		"1: STR v3.8, [v0+0].8",
		"1: LDR v3.8, [s2+8].8",
		"1: STR v3.8, [v0+8].8",
		"1: LDR v4.8, [s1+0].8",
		"1: STR v4.8, [v0+32].8",
		"1: LDR v4.8, [s1+8].8",
		"1: STR v4.8, [v0+40].8",
		"1: ADD v5.8, v0.8, $260",
		"1: LDR v6.8, [v5+0].8",
		"1: STR v6.8, [s3+0].8",
		"1: LDR v6.8, [v5+8].8",
		"1: STR v6.8, [s3+8].8",
		"1: ADD v7.8, v0.8, $260",
		"1: LDR v8.8, [s3+0].8",
		"1: STR v8.8, [v7+0].8",
		"1: LDR v8.8, [s3+8].8",
		"1: STR v8.8, [v7+8].8",
		"1: RET mask=0",
		NULL
	};

	/* 260 is not a multiple of eight and is past the unscaled reach, so the address is made in a register first and the two eight-byte moves are at 0 and 8 from it. */
	expect_function("f128 copy load store", ir, "f", expected);
}

/* Checks a64 fp every opcode covered: every floating IR operation was lowered by a function above, and no instruction read more than two registers of one class (the limit the register allocator relies on). */
static void
test_a64_fp_every_opcode_covered(void)
{
	static const enum ir_op operations[] = {
		IR_FADD, IR_FSUB, IR_FMUL, IR_FDIV, IR_FNEG, IR_FCMP,
		IR_SITOFP, IR_UITOFP, IR_FPTOSI, IR_FPTOUI, IR_FPEXT, IR_FPTRUNC,
		IR_CONST, IR_COPY, IR_LOAD, IR_STORE
	};
	unsigned number;

	/* Each operation was lowered by at least one test above. */
	for (number = 0;
	     number < sizeof(operations) / sizeof(operations[0]);
	     number++) {
		if (!covered_operations[operations[number]])
			printf("  operation %s was never lowered\n", ir_op_name(operations[number]));

		CHECK_I64(covered_operations[operations[number]], 1);
	}

	/* An instruction reads at most two virtual registers of one class. */
	CHECK(most_uses_in_one_class <= 2);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_a64_fp_const_zero_and_bits();
	test_a64_fp_arith();
	test_a64_fp_neg();
	test_a64_fp_compare_conditions();
	test_a64_fp_compare_fused_branch();
	test_a64_fp_int_conversions();
	test_a64_fp_resize();
	test_a64_fp_copy_load_store();
	test_a64_f128_arith_calls();
	test_a64_f128_compare_helpers();
	test_a64_f128_negate_sign_bit();
	test_a64_f128_conversions();
	test_a64_f128_constant_store();
	test_a64_f128_copy_load_store();
	test_a64_fp_every_opcode_covered();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_fp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
