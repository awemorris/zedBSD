/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of riscv64 floating point.
 *
 * Every function is written as IR text, lowered, and its machine code is
 * printed one instruction per line as "block: OPCODE operands" and compared
 * with a text written by hand from the selection rules of the design and the
 * instruction semantics of [RVISA]: operands are written destination first;
 * "vN" is virtual register N (the registers of the IR function come first,
 * in order, a long double having none, then the temporaries the selection
 * makes), "%name" a physical register by its ABI name, "$N" an immediate,
 * "[base+disp].N" a memory access of N bytes, "[slotN+disp]" a frame slot,
 * "$name" a symbol and "bN" a block.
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
#include "riscv64/rv.h"

/* The names of the MIR opcodes, indexed by the opcode. */
static const char *const opcode_names[RV_OP_LIMIT] = {
	"?",
	"MV", "LI", "LUI", "LA",
	"ADD", "ADDW", "SUB", "SUBW", "AND", "OR", "XOR",
	"SLL", "SLLW", "SRL", "SRLW", "SRA", "SRAW", "SLT", "SLTU",
	"ADDI", "ADDIW", "ANDI", "ORI", "XORI", "SLTI", "SLTIU",
	"SLLI", "SLLIW", "SRLI", "SRLIW", "SRAI", "SRAIW",
	"MUL", "MULW", "DIV", "DIVU", "DIVW", "DIVUW", "REM", "REMU", "REMW", "REMUW",
	"LB", "LH", "LW", "LD", "LBU", "LHU", "LWU",
	"SB", "SH", "SW", "SD",
	"SLOTADDR",
	"BCC", "J", "JMP_TABLE", "JT_TARGET", "CALL", "CALLR", "RET",
	"SUB_SP", "ALLOCA_ADDR",
	"FLW", "FLD", "FSW", "FSD",
	"FMV_S", "FMV_D", "FNEG_S", "FNEG_D",
	"FADD_S", "FADD_D", "FSUB_S", "FSUB_D", "FMUL_S", "FMUL_D", "FDIV_S", "FDIV_D",
	"FEQ_S", "FEQ_D", "FLT_S", "FLT_D", "FLE_S", "FLE_D",
	"FCVT_S_D", "FCVT_D_S",
	"FCVT_W_S", "FCVT_WU_S", "FCVT_L_S", "FCVT_LU_S",
	"FCVT_W_D", "FCVT_WU_D", "FCVT_L_D", "FCVT_LU_D",
	"FCVT_S_W", "FCVT_S_WU", "FCVT_S_L", "FCVT_S_LU",
	"FCVT_D_W", "FCVT_D_WU", "FCVT_D_L", "FCVT_D_LU",
	"FMV_X_W", "FMV_X_D", "FMV_W_X", "FMV_D_X",
	"SP_SAVE", "SP_RESTORE",
	"LR", "SC", "AMO", "FENCE", "CAS", "ATOMIC_SUBWORD",
	"TLS_LE", "TLS_IE", "TLS_GD",
	"ASM", "TRAP", "MULHU", "MULH"
};

/* The ABI names of the physical registers, indexed by the register number of the target (x0 is 1, f0 is 33). */
static const char *const register_names[RV_REG_LIMIT] = {
	"?",
	"zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2",
	"s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
	"a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7",
	"s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6",
	"ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7",
	"fs0", "fs1", "fa0", "fa1", "fa2", "fa3", "fa4", "fa5",
	"fa6", "fa7", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7",
	"fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11"
};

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

/* Writes one register operand. */
static void
print_register(
	struct zc_buf *out,
	cg_reg reg)
{
	/* A virtual register is numbered from CG_VREG_BASE; a physical one has a name. */
	if (reg >= CG_VREG_BASE)
		zc_buf_printf(out, "v%u", (unsigned)(reg - CG_VREG_BASE));
	else
		zc_buf_printf(out, "%%%s", register_names[reg]);
}

/* Writes one operand of an instruction. */
static void
print_operand(
	struct zc_buf *out,
	const struct ir_module *module,
	const struct cg_inst *inst,
	unsigned position)
{
	static const char *const condition_names[8] = { "EQ", "NE", "?", "?", "LT", "GE", "LTU", "GEU" };
	const struct cg_operand *operand;
	const struct ir_symbol *symbol;
	const char *reference;
	unsigned long packed;

	operand = &inst->op[position];

	/* The condition of a branch, the mask of a return and the packed registers of a call are not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == RV_BCC && position == 0) {
		zc_buf_puts(out, condition_names[operand->u.imm & 7]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == RV_RET) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && (inst->opcode == RV_CALL || inst->opcode == RV_CALLR)) {
		packed = (unsigned long)operand->u.imm;
		zc_buf_printf(out, "{gp=%lu fp=%lu stack=%lu}", packed & 15UL, (packed >> 4) & 15UL, packed >> 8);
		return;
	}

	/* Writes the operand by its kind. */
	switch (operand->kind) {
	case CG_OPD_REG:
		print_register(out, operand->u.reg);
		break;

	case CG_OPD_IMM:
		zc_buf_printf(out, "$%ld", (long)operand->u.imm);
		break;

	case CG_OPD_MEM:
		zc_buf_putc(out, '[');
		if (operand->u.mem.slot >= 0)
			zc_buf_printf(out, "slot%ld", (long)operand->u.mem.slot);
		else
			print_register(out, operand->u.mem.base);

		zc_buf_printf(out, "%+ld].%u", (long)operand->u.mem.disp, operand->size);
		break;

	case CG_OPD_SYM:
		symbol = ir_symbol_at(module, operand->u.sym.symbol - 1);
		reference = "pcrel";
		if (operand->u.sym.ref == CG_REF_CALL)
			reference = "call";
		else if (operand->u.sym.ref == CG_REF_GOT)
			reference = "got";

		zc_buf_printf(out, "$%s", symbol->name);
		if (operand->u.sym.addend != 0)
			zc_buf_printf(out, "%+ld", (long)operand->u.sym.addend);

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
			zc_buf_printf(out, "%u: %s", (unsigned)block_number, opcode_names[inst->opcode]);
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

/* Parses IR text into a fresh module of the riscv64 target; the lines end with NULL. */
static void
fixture_parse(
	struct fixture *fx,
	const char *const *lines)
{
	struct zc_buf text;
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_rv_fp", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_riscv64, &fx->diag);

	/* Reads the text. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	status = ir_parse((const char *)text.data, text.length, "case.ir", &fx->module);
	zc_buf_free(&text);
	CHECK_I64(status, 0);
	if (status == 0)
		fx->parsed = 1;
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

/* Checks that every register and immediate operand of a machine function is eight bytes wide. */
static void
check_operand_sizes(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;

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
				if (inst->op[position].kind == CG_OPD_REG || inst->op[position].kind == CG_OPD_IMM)
					CHECK_U64(inst->op[position].size, 8);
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
	int status;

	/* Lowers it as the code generator would. */
	fx->ir = fixture_function(fx, name);
	if (fx->ir == NULL)
		return;

	cg_func_init(&fx->func, &fx->arena, name);
	status = rv_lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, &rv_cg_target_ops);
	status = cg_verify(&fx->func, &rv_cg_target_ops, 0, &fx->diag);
	CHECK_I64(status, 0);

	/* Every register and immediate operand is as wide as the machine register. */
	check_operand_sizes(&fx->func);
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

/* Compares the machine code of a lowered fixture with the expected lines. */
static void
compare_lowered(
	const char *name,
	const struct fixture *fx,
	const char *const *expected_lines)
{
	struct zc_buf actual;
	struct zc_buf expected;

	if (!fx->lowered)
		return;

	/* Compares the printed machine code with the hand-written text. */
	zc_buf_init(&actual);
	zc_buf_init(&expected);
	print_function(&actual, &fx->module, &fx->func);
	join_lines(&expected, expected_lines);
	zc_buf_putc(&expected, 0);
	compare_text(name, (const char *)actual.data, (const char *)expected.data);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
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

	/* Lowers the function. */
	fixture_parse(&fx, ir_lines);
	if (fx.parsed)
		fixture_lower(&fx, function);

	compare_lowered(name, &fx, expected_lines);
	fixture_close(&fx);
}

/*
 * Checks rv fp const zero and bits: positive zero is fmv from the zero
 * register; every other constant is the bits of the object made in an integer
 * register (a float as its 32 bits sign-extended, the form of a 32-bit integer)
 * and moved across by fmv.w.x or fmv.d.x.
 */
static void
test_rv_fp_const_zero_and_bits(void)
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
		"  v7 = const.f32 0xffffffff",
		"  v8 = const.f64 0x400921fb54442d18",
		"  v9 = const.f32 0x7fc00000",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: J b1",
		"1: FMV_W_X v0, %zero",
		"1: FMV_D_X v1, %zero",
		"1: LI v9, $1065353216",
		"1: FMV_W_X v2, v9",
		"1: LI v10, $4607182418800017408",
		"1: FMV_D_X v3, v10",
		"1: LI v11, $-9223372036854775808",
		"1: FMV_D_X v4, v11",
		"1: LI v12, $-2147483648",
		"1: FMV_W_X v5, v12",
		"1: LI v13, $-1",
		"1: FMV_W_X v6, v13",
		"1: LI v14, $4614256656552045848",
		"1: FMV_D_X v7, v14",
		"1: LI v15, $2143289344",
		"1: FMV_W_X v8, v15",
		"1: RET mask=0",
		NULL
	};

	/* 1.0f is exponent 127 (0x7f) shifted to bit 23: 0x3f800000 = 1065353216; 1.0 is exponent 1023 shifted to bit 52: 0x3ff0000000000000 = 4607182418800017408; the sign bit alone is the most negative integer; a float whose bit 31 is set is the negative 32-bit integer (0x80000000 is -2147483648, all ones is -1); pi is 0x400921fb54442d18 = 4614256656552045848; the quiet NaN of a float is 0x7fc00000 = 2143289344. */
	expect_function("const", ir, "f", expected);
}

/* Checks rv fp arith s d: each operation is the instruction of its own in the width of the type, with the operands in the order written, so that a difference or a quotient has them the right way round. */
static void
test_rv_fp_arith_s_d(void)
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
		"0: FMV_S v0, %fa0",
		"0: FMV_S v1, %fa1",
		"0: FMV_D v2, %fa2",
		"0: FMV_D v3, %fa3",
		"0: J b1",
		"1: FADD_S v4, v0, v1",
		"1: FSUB_S v5, v0, v1",
		"1: FMUL_S v6, v4, v5",
		"1: FDIV_S v7, v6, v0",
		"1: FADD_D v8, v2, v3",
		"1: FSUB_D v9, v3, v2",
		"1: FMUL_D v10, v8, v9",
		"1: FDIV_D v11, v10, v2",
		"1: FADD_D v12, v2, v2",
		"1: FMV_D %fa0, v11",
		"1: RET mask=4",
		NULL
	};

	/* The two floats and the two doubles come in fa0 to fa3; the difference of the doubles is the second minus the first as written. */
	expect_function("arith", ir, "f", expected);
}

/* Checks rv fp neg: a negation is fsgnjn of the register with itself, in the width of the type. */
static void
test_rv_fp_neg(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = fneg.f32 v1",
		"  v4 = fneg.f64 v2",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMV_S v0, %fa0",
		"0: FMV_D v1, %fa1",
		"0: J b1",
		"1: FNEG_S v2, v0",
		"1: FNEG_D v3, v1",
		"1: FMV_D %fa0, v3",
		"1: RET mask=4",
		NULL
	};

	/* The float comes in fa0 and the double in fa1; the result is returned in fa0. */
	expect_function("neg", ir, "f", expected);
}

/* Checks rv fp compare all conditions: the six conditions use feq, flt and fle, swapped for greater and greater-or-equal and inverted for not-equal, in both widths. */
static void
test_rv_fp_compare_all_conditions(void)
{
	static const char *const double_ir[] = {
		"func $f global (f64 v1, f64 v2) -> void {",
		"b0:",
		"  v3 = fcmp.feq.f64 v1, v2",
		"  v4 = fcmp.fne.f64 v1, v2",
		"  v5 = fcmp.flt.f64 v1, v2",
		"  v6 = fcmp.fle.f64 v1, v2",
		"  v7 = fcmp.fgt.f64 v1, v2",
		"  v8 = fcmp.fge.f64 v1, v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: FMV_D v0, %fa0",
		"0: FMV_D v1, %fa1",
		"0: J b1",
		"1: FEQ_D v2, v0, v1",
		"1: FEQ_D v3, v0, v1",
		"1: XORI v3, v3, $1",
		"1: FLT_D v4, v0, v1",
		"1: FLE_D v5, v0, v1",
		"1: FLT_D v6, v1, v0",
		"1: FLE_D v7, v1, v0",
		"1: RET mask=0",
		NULL
	};
	static const char *const float_ir[] = {
		"func $f global (f32 v1, f32 v2) -> void {",
		"b0:",
		"  v3 = fcmp.feq.f32 v1, v2",
		"  v4 = fcmp.fne.f32 v1, v2",
		"  v5 = fcmp.flt.f32 v1, v2",
		"  v6 = fcmp.fle.f32 v1, v2",
		"  v7 = fcmp.fgt.f32 v1, v2",
		"  v8 = fcmp.fge.f32 v1, v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const float_expected[] = {
		"0: FMV_S v0, %fa0",
		"0: FMV_S v1, %fa1",
		"0: J b1",
		"1: FEQ_S v2, v0, v1",
		"1: FEQ_S v3, v0, v1",
		"1: XORI v3, v3, $1",
		"1: FLT_S v4, v0, v1",
		"1: FLE_S v5, v0, v1",
		"1: FLT_S v6, v1, v0",
		"1: FLE_S v7, v1, v0",
		"1: RET mask=0",
		NULL
	};

	/* feq, flt and fle write 0 for an unordered pair, so equal, less and less-or-equal are right as they are; not-equal is the inverse of feq, true for NaN as C wants; greater is less with the operands swapped. */
	expect_function("compare double", double_ir, "f", double_expected);
	expect_function("compare float", float_ir, "f", float_expected);
}

/* Checks rv fp compare fused branch: a comparison whose only use is the branch after it becomes the comparison in a temporary and a branch on it against zero (equal for the inverted ones), then the jump. */
static void
test_rv_fp_compare_fused_branch(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.flt.f64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  v4 = fcmp.fne.f64 v1, v2",
		"  cbr v4, b1, b3",
		"b3:",
		"  v5 = fcmp.fgt.f64 v1, v2",
		"  cbr v5, b1, b4",
		"b4:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMV_D v0, %fa0",
		"0: FMV_D v1, %fa1",
		"0: J b1",
		"1: FLT_D v5, v0, v1",
		"1: BCC NE, v5, %zero, b2",
		"1: J b3",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: FEQ_D v6, v0, v1",
		"3: BCC EQ, v6, %zero, b2",
		"3: J b4",
		"4: FLT_D v7, v1, v0",
		"4: BCC NE, v7, %zero, b2",
		"4: J b5",
		"5: LI %a0, $0",
		"5: RET mask=1",
		NULL
	};
	static const char *const single_ir[] = {
		"func $g global (f32 v1, f32 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fle.f32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const single_expected[] = {
		"0: FMV_S v0, %fa0",
		"0: FMV_S v1, %fa1",
		"0: J b1",
		"1: FLE_S v3, v0, v1",
		"1: BCC NE, v3, %zero, b2",
		"1: J b3",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LI %a0, $0",
		"3: RET mask=1",
		NULL
	};

	/* The three IR blocks that compare are machine blocks 1, 3 and 4; the true block is machine block 2. Not-equal is feq inverted, so it branches when the temporary is zero. */
	expect_function("fused double", ir, "f", expected);
	expect_function("fused float", single_ir, "g", single_expected);
}

/* Checks rv fp int to fp widths: a signed integer is the word or doubleword conversion of its canonical register; an unsigned word or doubleword has its own; an unsigned byte or halfword is extended with zeros and converted as a doubleword; the result is a float or a double. */
static void
test_rv_fp_int_to_fp_widths(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i16 v2, i32 v3, i64 v4) -> void {",
		"b0:",
		"  v5 = sitofp.f64.i8 v1",
		"  v6 = sitofp.f64.i16 v2",
		"  v7 = sitofp.f64.i32 v3",
		"  v8 = sitofp.f64.i64 v4",
		"  v9 = uitofp.f64.i8 v1",
		"  v10 = uitofp.f64.i16 v2",
		"  v11 = uitofp.f64.i32 v3",
		"  v12 = uitofp.f64.i64 v4",
		"  v13 = sitofp.f32.i32 v3",
		"  v14 = sitofp.f32.i64 v4",
		"  v15 = uitofp.f32.i32 v3",
		"  v16 = uitofp.f32.i64 v4",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: SLLI v0, v0, $56",
		"0: SRAI v0, v0, $56",
		"0: MV v1, %a1",
		"0: SLLI v1, v1, $48",
		"0: SRAI v1, v1, $48",
		"0: MV v2, %a2",
		"0: MV v3, %a3",
		"0: J b1",
		"1: FCVT_D_W v4, v0",
		"1: FCVT_D_W v5, v1",
		"1: FCVT_D_W v6, v2",
		"1: FCVT_D_L v7, v3",
		"1: ANDI v16, v0, $255",
		"1: FCVT_D_L v8, v16",
		"1: SLLI v17, v1, $48",
		"1: SRLI v17, v17, $48",
		"1: FCVT_D_L v9, v17",
		"1: FCVT_D_WU v10, v2",
		"1: FCVT_D_LU v11, v3",
		"1: FCVT_S_W v12, v2",
		"1: FCVT_S_L v13, v3",
		"1: FCVT_S_WU v14, v2",
		"1: FCVT_S_LU v15, v3",
		"1: RET mask=0",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $g global () -> void {",
		"b0:",
		"  v1 = sitofp.f64.i32 -5",
		"  v2 = uitofp.f64.i8 255",
		"  v3 = uitofp.f64.i32 0",
		"  ret",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: J b1",
		"1: LI v3, $-5",
		"1: FCVT_D_W v0, v3",
		"1: LI v4, $255",
		"1: FCVT_D_L v1, v4",
		"1: FCVT_D_WU v2, %zero",
		"1: RET mask=0",
		NULL
	};

	/* A byte of an unsigned value is masked to 255 (a byte), a halfword is shifted up by 48 and back, so that the high bits are zero and the signed doubleword conversion gives the unsigned value; the zero-extending temporaries come after the twelve registers of the function and the four parameters. */
	expect_function("int to fp", ir, "f", expected);
	expect_function("int to fp constants", constant_ir, "g", constant_expected);
}

/* Checks rv fp fp to int rtz: a conversion to an integer is the word (or doubleword for 64 bits) form of the signed or unsigned conversion from the width of the source, and a byte or halfword result is put back into its canonical form. The rounding mode toward zero is the instruction's fixed one. */
static void
test_rv_fp_fp_to_int_rtz(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f32 v2) -> void {",
		"b0:",
		"  v3 = fptosi.i8.f64 v1",
		"  v4 = fptosi.i16.f64 v1",
		"  v5 = fptosi.i32.f64 v1",
		"  v6 = fptosi.i64.f64 v1",
		"  v7 = fptoui.i8.f64 v1",
		"  v8 = fptoui.i16.f64 v1",
		"  v9 = fptoui.i32.f64 v1",
		"  v10 = fptoui.i64.f64 v1",
		"  v11 = fptosi.i32.f32 v2",
		"  v12 = fptosi.i64.f32 v2",
		"  v13 = fptoui.i32.f32 v2",
		"  v14 = fptoui.i64.f32 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMV_D v0, %fa0",
		"0: FMV_S v1, %fa1",
		"0: J b1",
		"1: FCVT_W_D v2, v0",
		"1: SLLI v2, v2, $56",
		"1: SRAI v2, v2, $56",
		"1: FCVT_W_D v3, v0",
		"1: SLLI v3, v3, $48",
		"1: SRAI v3, v3, $48",
		"1: FCVT_W_D v4, v0",
		"1: FCVT_L_D v5, v0",
		"1: FCVT_WU_D v6, v0",
		"1: SLLI v6, v6, $56",
		"1: SRAI v6, v6, $56",
		"1: FCVT_WU_D v7, v0",
		"1: SLLI v7, v7, $48",
		"1: SRAI v7, v7, $48",
		"1: FCVT_WU_D v8, v0",
		"1: FCVT_LU_D v9, v0",
		"1: FCVT_W_S v10, v1",
		"1: FCVT_L_S v11, v1",
		"1: FCVT_WU_S v12, v1",
		"1: FCVT_LU_S v13, v1",
		"1: RET mask=0",
		NULL
	};

	/* The unsigned word conversion writes the sign extension of its 32 bits, which is the canonical form of an int, so no fix-up follows it for 32 bits. */
	expect_function("fp to int", ir, "f", expected);
}

/* Checks rv fp resize: a float becomes a double by fcvt.d.s and a double a float by fcvt.s.d. */
static void
test_rv_fp_resize(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f64 v2) -> void {",
		"b0:",
		"  v3 = fpext.f64.f32 v1",
		"  v4 = fptrunc.f32.f64 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMV_S v0, %fa0",
		"0: FMV_D v1, %fa1",
		"0: J b1",
		"1: FCVT_D_S v2, v0",
		"1: FCVT_S_D v3, v1",
		"1: RET mask=0",
		NULL
	};

	expect_function("resize", ir, "f", expected);
}

/* Checks rv fp load store copy: loads and stores use the width of the type through a register, a slot or a displacement made in a register; a copy is the sign injection of the register with itself. */
static void
test_rv_fp_load_store_copy(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, f32 v2, f64 v3) -> f64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v4 = load.f64 [v1+8] align 8",
		"  v5 = load.f32 [v1+2040] align 4",
		"  store.f64 [v1+16], v3 align 8",
		"  store.f32 [v1+4], v2 align 4",
		"  v6 = copy.f64 v4",
		"  v7 = copy.f32 v5",
		"  v8 = load.f64 [v1+4096] align 8",
		"  v9 = slotaddr s0",
		"  store.f64 [v9+0], v3 align 8",
		"  v10 = slotaddr s0",
		"  v11 = load.f32 [v10+4] align 4",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: FMV_S v1, %fa0",
		"0: FMV_D v2, %fa1",
		"0: J b1",
		"1: FLD v3, [v0+8].8",
		"1: FLW v4, [v0+2040].4",
		"1: FSD [v0+16].8, v2",
		"1: FSW [v0+4].4, v1",
		"1: FMV_D v5, v3",
		"1: FMV_S v6, v4",
		"1: LI v11, $4096",
		"1: ADD v11, v0, v11",
		"1: FLD v7, [v11+0].8",
		"1: FSD [slot0+0].8, v2",
		"1: FLW v10, [slot0+4].4",
		"1: FMV_D %fa0, v5",
		"1: RET mask=4",
		NULL
	};

	/* An offset of 4096 does not fit the 12-bit displacement, so the address is made in a register first; the address of the slot is folded into its accesses. */
	expect_function("load store copy", ir, "f", expected);
}

/* Checks rv f128 arith calls: each operation loads the two words of its operands into a0 to a3 in the order written (the left one first, which a difference and a quotient need), calls the helper of its own and stores a0 and a1 into the result's slot. */
static void
test_rv_f128_arith_calls(void)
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
		"0: SD [slot0+0].8, %a0",
		"0: SD [slot0+8].8, %a1",
		"0: SD [slot1+0].8, %a2",
		"0: SD [slot1+8].8, %a3",
		"0: J b1",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: LD %a2, [slot1+0].8",
		"1: LD %a3, [slot1+8].8",
		"1: CALL $__addtf3 call, {gp=4 fp=0 stack=0}",
		"1: SD [slot2+0].8, %a0",
		"1: SD [slot2+8].8, %a1",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: LD %a2, [slot1+0].8",
		"1: LD %a3, [slot1+8].8",
		"1: CALL $__subtf3 call, {gp=4 fp=0 stack=0}",
		"1: SD [slot3+0].8, %a0",
		"1: SD [slot3+8].8, %a1",
		"1: LD %a0, [slot2+0].8",
		"1: LD %a1, [slot2+8].8",
		"1: LD %a2, [slot3+0].8",
		"1: LD %a3, [slot3+8].8",
		"1: CALL $__multf3 call, {gp=4 fp=0 stack=0}",
		"1: SD [slot4+0].8, %a0",
		"1: SD [slot4+8].8, %a1",
		"1: LD %a0, [slot4+0].8",
		"1: LD %a1, [slot4+8].8",
		"1: LD %a2, [slot0+0].8",
		"1: LD %a3, [slot0+8].8",
		"1: CALL $__divtf3 call, {gp=4 fp=0 stack=0}",
		"1: SD [slot5+0].8, %a0",
		"1: SD [slot5+8].8, %a1",
		"1: LD %a0, [slot1+0].8",
		"1: LD %a1, [slot1+8].8",
		"1: LD %a2, [slot0+0].8",
		"1: LD %a3, [slot0+8].8",
		"1: CALL $__subtf3 call, {gp=4 fp=0 stack=0}",
		"1: SD [slot6+0].8, %a0",
		"1: SD [slot6+8].8, %a1",
		"1: RET mask=0",
		NULL
	};

	/* The two parameters come in a0 to a3; the slots are numbered by the registers of the function, one 16-byte slot for each long double. */
	expect_function("f128 arith", ir, "f", expected);
}

/* Checks rv f128 compare each: each condition calls the helper of its own and tests the status in a0 against zero by the test of its own (the helper's return convention makes an unordered pair false for every condition but not-equal), as a value or fused with the branch. */
static void
test_rv_f128_compare_each(void)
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
		"0: SD [slot0+0].8, %a0",
		"0: SD [slot0+8].8, %a1",
		"0: SD [slot1+0].8, %a2",
		"0: SD [slot1+8].8, %a3",
		"0: J b1",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: LD %a2, [slot1+0].8",
		"1: LD %a3, [slot1+8].8",
		"1: CALL $__eqtf2 call, {gp=4 fp=0 stack=0}",
		"1: MV v0, %a0",
		"1: SLTIU v0, v0, $1",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: LD %a2, [slot1+0].8",
		"1: LD %a3, [slot1+8].8",
		"1: CALL $__netf2 call, {gp=4 fp=0 stack=0}",
		"1: MV v1, %a0",
		"1: SLTU v1, %zero, v1",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: LD %a2, [slot1+0].8",
		"1: LD %a3, [slot1+8].8",
		"1: CALL $__lttf2 call, {gp=4 fp=0 stack=0}",
		"1: MV v2, %a0",
		"1: SLT v2, v2, %zero",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: LD %a2, [slot1+0].8",
		"1: LD %a3, [slot1+8].8",
		"1: CALL $__letf2 call, {gp=4 fp=0 stack=0}",
		"1: MV v3, %a0",
		"1: SLTI v3, v3, $1",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: LD %a2, [slot1+0].8",
		"1: LD %a3, [slot1+8].8",
		"1: CALL $__gttf2 call, {gp=4 fp=0 stack=0}",
		"1: MV v4, %a0",
		"1: SLT v4, %zero, v4",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: LD %a2, [slot1+0].8",
		"1: LD %a3, [slot1+8].8",
		"1: CALL $__getf2 call, {gp=4 fp=0 stack=0}",
		"1: MV v5, %a0",
		"1: SLT v5, v5, %zero",
		"1: XORI v5, v5, $1",
		"1: RET mask=0",
		NULL
	};
	static const char *const fused_ir[] = {
		"func $g global (f128 v1, f128 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.feq.f128 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  v4 = fcmp.fne.f128 v1, v2",
		"  cbr v4, b1, b3",
		"b3:",
		"  v5 = fcmp.flt.f128 v1, v2",
		"  cbr v5, b1, b4",
		"b4:",
		"  v6 = fcmp.fle.f128 v1, v2",
		"  cbr v6, b1, b5",
		"b5:",
		"  v7 = fcmp.fgt.f128 v1, v2",
		"  cbr v7, b1, b6",
		"b6:",
		"  v8 = fcmp.fge.f128 v1, v2",
		"  cbr v8, b1, b7",
		"b7:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const fused_expected[] = {
		"0: SD [slot0+0].8, %a0",
		"0: SD [slot0+8].8, %a1",
		"0: SD [slot1+0].8, %a2",
		"0: SD [slot1+8].8, %a3",
		"0: J b1",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: LD %a2, [slot1+0].8",
		"1: LD %a3, [slot1+8].8",
		"1: CALL $__eqtf2 call, {gp=4 fp=0 stack=0}",
		"1: MV v0, %a0",
		"1: BCC EQ, v0, %zero, b2",
		"1: J b3",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LD %a0, [slot0+0].8",
		"3: LD %a1, [slot0+8].8",
		"3: LD %a2, [slot1+0].8",
		"3: LD %a3, [slot1+8].8",
		"3: CALL $__netf2 call, {gp=4 fp=0 stack=0}",
		"3: MV v1, %a0",
		"3: BCC NE, v1, %zero, b2",
		"3: J b4",
		"4: LD %a0, [slot0+0].8",
		"4: LD %a1, [slot0+8].8",
		"4: LD %a2, [slot1+0].8",
		"4: LD %a3, [slot1+8].8",
		"4: CALL $__lttf2 call, {gp=4 fp=0 stack=0}",
		"4: MV v2, %a0",
		"4: BCC LT, v2, %zero, b2",
		"4: J b5",
		"5: LD %a0, [slot0+0].8",
		"5: LD %a1, [slot0+8].8",
		"5: LD %a2, [slot1+0].8",
		"5: LD %a3, [slot1+8].8",
		"5: CALL $__letf2 call, {gp=4 fp=0 stack=0}",
		"5: MV v3, %a0",
		"5: BCC GE, %zero, v3, b2",
		"5: J b6",
		"6: LD %a0, [slot0+0].8",
		"6: LD %a1, [slot0+8].8",
		"6: LD %a2, [slot1+0].8",
		"6: LD %a3, [slot1+8].8",
		"6: CALL $__gttf2 call, {gp=4 fp=0 stack=0}",
		"6: MV v4, %a0",
		"6: BCC LT, %zero, v4, b2",
		"6: J b7",
		"7: LD %a0, [slot0+0].8",
		"7: LD %a1, [slot0+8].8",
		"7: LD %a2, [slot1+0].8",
		"7: LD %a3, [slot1+8].8",
		"7: CALL $__getf2 call, {gp=4 fp=0 stack=0}",
		"7: MV v5, %a0",
		"7: BCC GE, v5, %zero, b2",
		"7: J b8",
		"8: LI %a0, $0",
		"8: RET mask=1",
		NULL
	};

	/* A helper returns zero for equal, a negative number for less, a positive one for greater, and for an unordered pair the number that makes every test but not-equal false. So equal is status == 0 (sltiu status, 1), not-equal status != 0 (sltu zero, status), less status < 0, less-or-equal status < 1, greater 0 < status, and greater-or-equal the inverse of less; the branches read the same tests, less-or-equal and greater with the zero register first. */
	expect_function("f128 compare", ir, "f", expected);
	expect_function("f128 compare fused", fused_ir, "g", fused_expected);
}

/* Checks rv f128 conversions: a float or double widens through fa0, an integer through a0 (a byte or halfword as an int: signed by its canonical register, unsigned extended with zeros), the narrowing and the integer conversions pass a0 and a1 and return in fa0 or a0 by the type, with a byte or halfword result put back into its canonical form. */
static void
test_rv_f128_conversions(void)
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
		"  v24 = fptoui.i32.f128 v9",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMV_S v0, %fa0",
		"0: FMV_D v1, %fa1",
		"0: MV v2, %a0",
		"0: SLLI v2, v2, $56",
		"0: SRAI v2, v2, $56",
		"0: MV v3, %a1",
		"0: SLLI v3, v3, $48",
		"0: SRAI v3, v3, $48",
		"0: MV v4, %a2",
		"0: MV v5, %a3",
		"0: J b1",
		"1: FMV_S %fa0, v0",
		"1: CALL $__extendsftf2 call, {gp=0 fp=1 stack=0}",
		"1: SD [slot0+0].8, %a0",
		"1: SD [slot0+8].8, %a1",
		"1: FMV_D %fa0, v1",
		"1: CALL $__extenddftf2 call, {gp=0 fp=1 stack=0}",
		"1: SD [slot1+0].8, %a0",
		"1: SD [slot1+8].8, %a1",
		"1: MV %a0, v2",
		"1: CALL $__floatsitf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot2+0].8, %a0",
		"1: SD [slot2+8].8, %a1",
		"1: MV %a0, v3",
		"1: CALL $__floatsitf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot3+0].8, %a0",
		"1: SD [slot3+8].8, %a1",
		"1: MV %a0, v4",
		"1: CALL $__floatsitf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot4+0].8, %a0",
		"1: SD [slot4+8].8, %a1",
		"1: MV %a0, v5",
		"1: CALL $__floatditf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot5+0].8, %a0",
		"1: SD [slot5+8].8, %a1",
		"1: ANDI v14, v2, $255",
		"1: MV %a0, v14",
		"1: CALL $__floatunsitf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot6+0].8, %a0",
		"1: SD [slot6+8].8, %a1",
		"1: SLLI v15, v3, $48",
		"1: SRLI v15, v15, $48",
		"1: MV %a0, v15",
		"1: CALL $__floatunsitf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot7+0].8, %a0",
		"1: SD [slot7+8].8, %a1",
		"1: MV %a0, v4",
		"1: CALL $__floatunsitf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot8+0].8, %a0",
		"1: SD [slot8+8].8, %a1",
		"1: MV %a0, v5",
		"1: CALL $__floatunditf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot9+0].8, %a0",
		"1: SD [slot9+8].8, %a1",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: CALL $__trunctfsf2 call, {gp=2 fp=0 stack=0}",
		"1: FMV_S v6, %fa0",
		"1: LD %a0, [slot1+0].8",
		"1: LD %a1, [slot1+8].8",
		"1: CALL $__trunctfdf2 call, {gp=2 fp=0 stack=0}",
		"1: FMV_D v7, %fa0",
		"1: LD %a0, [slot2+0].8",
		"1: LD %a1, [slot2+8].8",
		"1: CALL $__fixtfsi call, {gp=2 fp=0 stack=0}",
		"1: MV v8, %a0",
		"1: SLLI v8, v8, $56",
		"1: SRAI v8, v8, $56",
		"1: LD %a0, [slot2+0].8",
		"1: LD %a1, [slot2+8].8",
		"1: CALL $__fixtfsi call, {gp=2 fp=0 stack=0}",
		"1: MV v9, %a0",
		"1: LD %a0, [slot2+0].8",
		"1: LD %a1, [slot2+8].8",
		"1: CALL $__fixtfdi call, {gp=2 fp=0 stack=0}",
		"1: MV v10, %a0",
		"1: LD %a0, [slot2+0].8",
		"1: LD %a1, [slot2+8].8",
		"1: CALL $__fixunstfsi call, {gp=2 fp=0 stack=0}",
		"1: MV v11, %a0",
		"1: SLLI v11, v11, $48",
		"1: SRAI v11, v11, $48",
		"1: LD %a0, [slot2+0].8",
		"1: LD %a1, [slot2+8].8",
		"1: CALL $__fixunstfdi call, {gp=2 fp=0 stack=0}",
		"1: MV v12, %a0",
		"1: LD %a0, [slot2+0].8",
		"1: LD %a1, [slot2+8].8",
		"1: CALL $__fixunstfsi call, {gp=2 fp=0 stack=0}",
		"1: MV v13, %a0",
		"1: RET mask=0",
		NULL
	};

	static const char *const constant_ir[] = {
		"func $h global () -> void {",
		"b0:",
		"  v1 = sitofp.f128.i32 -5",
		"  v2 = uitofp.f128.i8 255",
		"  v3 = sitofp.f128.i64 0",
		"  v4 = uitofp.f128.i32 7",
		"  ret",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: J b1",
		"1: LI v0, $-5",
		"1: MV %a0, v0",
		"1: CALL $__floatsitf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot0+0].8, %a0",
		"1: SD [slot0+8].8, %a1",
		"1: LI v1, $255",
		"1: MV %a0, v1",
		"1: CALL $__floatunsitf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot1+0].8, %a0",
		"1: SD [slot1+8].8, %a1",
		"1: MV %a0, %zero",
		"1: CALL $__floatditf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot2+0].8, %a0",
		"1: SD [slot2+8].8, %a1",
		"1: LI v2, $7",
		"1: MV %a0, v2",
		"1: CALL $__floatunsitf call, {gp=1 fp=0 stack=0}",
		"1: SD [slot3+0].8, %a0",
		"1: SD [slot3+8].8, %a1",
		"1: RET mask=0",
		NULL
	};

	/* The long double registers v7 to v16 are the slots 0 to 9 and have no virtual register, so the six parameters and the results v17 to v24 are v0 to v13 and the temporaries start at v14. */
	expect_function("f128 conversions", ir, "f", expected);

	/* A constant source is made in a register (zero is the zero register), and the result of the first instruction is the register v1. */
	expect_function("f128 conversions of constants", constant_ir, "h", constant_expected);
}

/* Checks rv f128 neg sign bit: a negation copies the lower eight bytes and exclusive-ors bit 63 of the upper eight, which is bit 127 of the format, with no call. */
static void
test_rv_f128_neg_sign_bit(void)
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
		"0: SD [slot0+0].8, %a0",
		"0: SD [slot0+8].8, %a1",
		"0: J b1",
		"1: LD v0, [slot0+0].8",
		"1: SD [slot1+0].8, v0",
		"1: LD v1, [slot0+8].8",
		"1: LI v2, $-9223372036854775808",
		"1: XOR v1, v1, v2",
		"1: SD [slot1+8].8, v1",
		"1: LD v3, [slot1+0].8",
		"1: SD [slot2+0].8, v3",
		"1: LD v4, [slot1+8].8",
		"1: LI v5, $-9223372036854775808",
		"1: XOR v4, v4, v5",
		"1: SD [slot2+8].8, v4",
		"1: RET mask=0",
		NULL
	};

	/* The mask is the most negative integer, bit 63 alone. */
	expect_function("f128 neg", ir, "f", expected);
}

/* Checks rv f128 const store: a constant is two 8-byte stores, the lower word first at offset 0 and the upper at offset 8, a word of zero from the zero register. */
static void
test_rv_f128_const_store(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.f128 0x3fff000000000000:0x0000000000000000",
		"  v2 = const.f128 0xc000000000000000:0x0000000000000000",
		"  v3 = const.f128 0x0000000000000000:0x0000000000000000",
		"  v4 = const.f128 0x0000000000000000:0xffffffffffffffff",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: J b1",
		"1: SD [slot0+0].8, %zero",
		"1: LI v0, $4611404543450677248",
		"1: SD [slot0+8].8, v0",
		"1: SD [slot1+0].8, %zero",
		"1: LI v1, $-4611686018427387904",
		"1: SD [slot1+8].8, v1",
		"1: SD [slot2+0].8, %zero",
		"1: SD [slot2+8].8, %zero",
		"1: LI v2, $-1",
		"1: SD [slot3+0].8, v2",
		"1: SD [slot3+8].8, %zero",
		"1: RET mask=0",
		NULL
	};

	/* 1.0 of binary128 has sign 0, exponent 16383 (0x3fff) and a zero mantissa, so its upper word is 0x3fff000000000000 = 4611404543450677248; -2.0 has sign 1 and exponent 16384 (0x4000): 0xc000000000000000, the integer -4611686018427387904; a lower word of all ones is -1. */
	expect_function("f128 const", ir, "f", expected);
}

/* Checks rv f128 load store copy: a load copies the two words of memory into the slot of its register, a store the other way, a copy between slots, each through one temporary register, eight bytes at a time. */
static void
test_rv_f128_load_store_copy(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, f128 v2) -> void {",
		"b0:",
		"  v3 = load.f128 [v1+16] align 16",
		"  store.f128 [v1+0], v3 align 16",
		"  v4 = copy.f128 v2",
		"  store.f128 [v1+32], v4 align 16",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: SD [slot0+0].8, %a1",
		"0: SD [slot0+8].8, %a2",
		"0: J b1",
		"1: LD v1, [v0+16].8",
		"1: SD [slot1+0].8, v1",
		"1: LD v1, [v0+24].8",
		"1: SD [slot1+8].8, v1",
		"1: LD v2, [slot1+0].8",
		"1: SD [v0+0].8, v2",
		"1: LD v2, [slot1+8].8",
		"1: SD [v0+8].8, v2",
		"1: LD v3, [slot0+0].8",
		"1: SD [slot2+0].8, v3",
		"1: LD v3, [slot0+8].8",
		"1: SD [slot2+8].8, v3",
		"1: LD v4, [slot2+0].8",
		"1: SD [v0+32].8, v4",
		"1: LD v4, [slot2+8].8",
		"1: SD [v0+40].8, v4",
		"1: RET mask=0",
		NULL
	};

	static const char *const narrow_ir[] = {
		"func $g global (i64 v1) -> void {",
		"b0:",
		"  v2 = load.f128 [v1+0] align 4",
		"  store.f128 [v1+16], v2 align 4",
		"  v3 = load.f128 [v1+0] align 0",
		"  ret",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LW v1, [v0+0].4",
		"1: SW [slot0+0].4, v1",
		"1: LW v1, [v0+4].4",
		"1: SW [slot0+4].4, v1",
		"1: LW v1, [v0+8].4",
		"1: SW [slot0+8].4, v1",
		"1: LW v1, [v0+12].4",
		"1: SW [slot0+12].4, v1",
		"1: LW v2, [slot0+0].4",
		"1: SW [v0+16].4, v2",
		"1: LW v2, [slot0+4].4",
		"1: SW [v0+20].4, v2",
		"1: LW v2, [slot0+8].4",
		"1: SW [v0+24].4, v2",
		"1: LW v2, [slot0+12].4",
		"1: SW [v0+28].4, v2",
		"1: LD v3, [v0+0].8",
		"1: SD [slot1+0].8, v3",
		"1: LD v3, [v0+8].8",
		"1: SD [slot1+8].8, v3",
		"1: RET mask=0",
		NULL
	};
	static const char *const edge_ir[] = {
		"func $h global (i64 v1) -> void {",
		"b0:",
		"  v2 = load.f128 [v1+2032] align 8",
		"  v3 = load.f128 [v1+2033] align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const edge_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LD v1, [v0+2032].8",
		"1: SD [slot0+0].8, v1",
		"1: LD v1, [v0+2040].8",
		"1: SD [slot0+8].8, v1",
		"1: ADDI v2, v0, $2033",
		"1: LD v3, [v2+0].8",
		"1: SD [slot1+0].8, v3",
		"1: LD v3, [v2+8].8",
		"1: SD [slot1+8].8, v3",
		"1: RET mask=0",
		NULL
	};

	/* The parameter v2 follows the integer one, so it comes in a1 and a2. */
	expect_function("f128 load store copy", ir, "f", expected);

	/* An object that is aligned to four bytes only is accessed a word at a time; an alignment of zero is taken as eight. */
	expect_function("f128 load store word aligned", narrow_ir, "g", narrow_expected);

	/* The 16 bytes at 2032 end at the last byte a 12-bit displacement reaches (2032 + 8 + 7 = 2047), the 16 bytes at 2033 do not, so that address is made in a register first. */
	expect_function("f128 load edge", edge_ir, "h", edge_expected);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_rv_fp_const_zero_and_bits();
	test_rv_fp_arith_s_d();
	test_rv_fp_neg();
	test_rv_fp_compare_all_conditions();
	test_rv_fp_compare_fused_branch();
	test_rv_fp_int_to_fp_widths();
	test_rv_fp_fp_to_int_rtz();
	test_rv_fp_resize();
	test_rv_fp_load_store_copy();
	test_rv_f128_arith_calls();
	test_rv_f128_compare_each();
	test_rv_f128_conversions();
	test_rv_f128_neg_sign_bit();
	test_rv_f128_const_store();
	test_rv_f128_load_store_copy();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_fp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
