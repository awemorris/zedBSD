/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of riscv64 instruction selection.
 *
 * Every function is written as IR text, lowered, and its machine code is
 * printed one instruction per line as "block: OPCODE operands" and compared
 * with a text written by hand from the selection rules: operands are
 * written destination first; "vN" is virtual register N (the registers of
 * the IR function come first, in order, then the temporaries the selection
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
	"ASM",
	"TRAP",
	"MULHU", "MULH"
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

/* Which IR operations a successfully lowered test function used; the last test reads it. */
static unsigned char covered_operations[IR_UNREACHABLE + 1];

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
	zc_diag_init(&fx->diag, "test_rv_isel", NULL);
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
	struct ir_block *block;
	uint32_t block_number;
	uint32_t inst_number;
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

/* Returns the first instruction of a machine function with an opcode, or NULL; skip says how many to pass. */
static const struct cg_inst *
find_instruction(
	const struct cg_func *func,
	uint32_t opcode,
	unsigned skip)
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
			if (inst->opcode != opcode)
				continue;

			if (skip == 0)
				return inst;

			skip--;
		}
	}

	/* None. */
	return NULL;
}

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

	rv_operand_info(inst, info);
}

/* Counts the registers of a CG_REG_NONE-terminated list. */
static unsigned
list_length(
	const cg_reg *list)
{
	unsigned count;

	count = 0;
	if (list == NULL)
		return 0;

	while (list[count] != CG_REG_NONE)
		count++;

	return count;
}

/* Tells whether a CG_REG_NONE-terminated list holds a register: 1 or 0. */
static int
list_has(
	const cg_reg *list,
	cg_reg reg)
{
	unsigned count;

	count = 0;
	if (list == NULL)
		return 0;

	while (list[count] != CG_REG_NONE) {
		if (list[count] == reg)
			return 1;

		count++;
	}

	return 0;
}

/* Patches the extension of the arguments of the first call of the function f of a fixture. */
static void
patch_call_extensions(
	struct fixture *fx,
	const enum ir_ext *extensions,
	unsigned count)
{
	struct ir_func *function;
	struct ir_block *block;
	struct ir_inst *inst;
	uint32_t inst_number;
	unsigned number;

	/* Finds the call in the first block. */
	function = fixture_function(fx, "f");
	if (function == NULL)
		return;

	block = ir_block_at(function, 0);
	for (inst_number = 0;
	     inst_number < ir_inst_count(block);
	     inst_number++) {
		inst = ir_inst_at(block, inst_number);
		if (inst->op != IR_CALL)
			continue;

		for (number = 0;
		     number < count;
		     number++)
			inst->call->args[number].ext = extensions[number];

		return;
	}
}

/* Checks rv lower add i32 addw: the 32-bit forms keep the canonical form by themselves; the result may be an operand. */
static void
test_rv_lower_add_i32_addw(void)
{
	static const char *const operations_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = add.i32 v1, v2",
		"  v4 = sub.i32 v3, 5",
		"  v5 = and.i32 v4, v1",
		"  v6 = or.i32 v5, v2",
		"  v7 = xor.i32 v6, v3",
		"  v8 = neg.i32 v7",
		"  v9 = not.i32 v8",
		"  v10 = copy.i32 v9",
		"  v11 = copy.i32 7",
		"  v12 = add.i32 v10, v11",
		"  br b1",
		"b1:",
		"  ret v12",
		"}",
		NULL
	};
	static const char *const operations_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: ADDW v2, v0, v1",
		"1: ADDIW v3, v2, $-5",
		"1: AND v4, v3, v0",
		"1: OR v5, v4, v1",
		"1: XOR v6, v5, v2",
		"1: SUBW v7, %zero, v6",
		"1: XORI v8, v7, $-1",
		"1: MV v9, v8",
		"1: LI v10, $7",
		"1: ADDW v11, v9, v10",
		"1: J b2",
		"2: MV %a0, v11",
		"2: RET mask=1",
		NULL
	};
	static const char *const multiply_ir[] = {
		"func $g global (i64 v1, i32 v2) -> i64 {",
		"b0:",
		"  v3 = mul.i64 v1, 3",
		"  v4 = mul.i32 v2, 3",
		"  v5 = mul.i64 3, v1",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const multiply_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: LI v5, $3",
		"1: MUL v2, v0, v5",
		"1: LI v6, $3",
		"1: MULW v3, v1, v6",
		"1: LI v7, $3",
		"1: MUL v4, v0, v7",
		"1: MV %a0, v2",
		"1: RET mask=1",
		NULL
	};
	static const char *const same_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v2 = sub.i32 v1, v2",
		"  v1 = add.i32 v1, v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const same_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: SUBW v1, v0, v1",
		"1: ADDW v0, v0, v0",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};

	/* A 32-bit operation is the W form, whose result is sign-extended by the instruction; an immediate that fits is the addiw of the negated value for a subtraction. */
	expect_function("operations", operations_ir, "f", operations_expected);

	/* A product always takes both factors in registers: a constant factor is made in one, and goes second. */
	expect_function("multiplication", multiply_ir, "g", multiply_expected);

	/* A three-address instruction may write a register it reads. */
	expect_function("result is an operand", same_ir, "f", same_expected);
}

/* Checks rv lower add imm range: 2047 is an addi, 2048 needs a register; a subtraction adds the negative when that fits. */
static void
test_rv_lower_add_imm_range(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = add.i64 v1, 2047",
		"  v3 = add.i64 v1, 2048",
		"  v4 = add.i64 v1, -2048",
		"  v5 = add.i64 v1, -2049",
		"  v6 = sub.i64 v1, 2048",
		"  v7 = sub.i64 v1, 2049",
		"  v8 = sub.i64 v1, -2047",
		"  v9 = sub.i64 v1, -2048",
		"  v10 = add.i64 5, v1",
		"  v11 = sub.i64 5, v1",
		"  v12 = and.i64 v1, 2048",
		"  v13 = xor.i64 v1, -1",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: ADDI v1, v0, $2047",
		"1: LI v13, $2048",
		"1: ADD v2, v0, v13",
		"1: ADDI v3, v0, $-2048",
		"1: LI v14, $-2049",
		"1: ADD v4, v0, v14",
		"1: ADDI v5, v0, $-2048",
		"1: LI v15, $2049",
		"1: SUB v6, v0, v15",
		"1: ADDI v7, v0, $2047",
		"1: LI v16, $-2048",
		"1: SUB v8, v0, v16",
		"1: ADDI v9, v0, $5",
		"1: LI v17, $5",
		"1: SUB v10, v17, v0",
		"1: LI v18, $2048",
		"1: AND v11, v0, v18",
		"1: XORI v12, v0, $-1",
		"1: MV %a0, v2",
		"1: RET mask=1",
		NULL
	};

	/* 2047 and -2048 are the ends of an addi; a subtraction by 2048 is the addi of -2048, and one by -2048 would need +2048, so it goes through a register. */
	expect_function("ranges", ir, "f", expected);
}

/* Checks rv lower i8 canonical: an 8-bit result that may leave its range is shifted up and arithmetically down; parameters and zero-extending returns are fixed up. */
static void
test_rv_lower_i8_canonical(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i8 v2) -> i8 {",
		"b0:",
		"  v3 = add.i8 v1, v2",
		"  v4 = sub.i8 v3, 1",
		"  v5 = mul.i8 v3, v4",
		"  v6 = neg.i8 v5",
		"  v7 = and.i8 v6, v1",
		"  v8 = not.i8 v7",
		"  v9 = shl.i8 v8, 2",
		"  v10 = ashr.i8 v9, 1",
		"  v11 = lshr.i8 v10, 1",
		"  ret v11",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: SLLI v0, v0, $56",
		"0: SRAI v0, v0, $56",
		"0: MV v1, %a1",
		"0: SLLI v1, v1, $56",
		"0: SRAI v1, v1, $56",
		"0: J b1",
		"1: ADD v2, v0, v1",
		"1: SLLI v2, v2, $56",
		"1: SRAI v2, v2, $56",
		"1: ADDI v3, v2, $-1",
		"1: SLLI v3, v3, $56",
		"1: SRAI v3, v3, $56",
		"1: MUL v4, v2, v3",
		"1: SLLI v4, v4, $56",
		"1: SRAI v4, v4, $56",
		"1: SUB v5, %zero, v4",
		"1: SLLI v5, v5, $56",
		"1: SRAI v5, v5, $56",
		"1: AND v6, v5, v0",
		"1: XORI v7, v6, $-1",
		"1: SLLI v8, v7, $2",
		"1: SLLI v8, v8, $56",
		"1: SRAI v8, v8, $56",
		"1: SRAI v9, v8, $1",
		"1: ANDI v11, v9, $255",
		"1: SRLI v10, v11, $1",
		"1: SLLI v10, v10, $56",
		"1: SRAI v10, v10, $56",
		"1: MV %a0, v10",
		"1: RET mask=1",
		NULL
	};
	static const char *const return_ir[] = {
		"func $f global (i8 v1) -> i8 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const zero_expected[] = {
		"0: MV v0, %a0",
		"0: SLLI v0, v0, $56",
		"0: SRAI v0, v0, $56",
		"0: J b1",
		"1: ANDI v1, v0, $255",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};
	static const char *const sign_expected[] = {
		"0: MV v0, %a0",
		"0: SLLI v0, v0, $56",
		"0: SRAI v0, v0, $56",
		"0: J b1",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $f global () -> i8 {",
		"b0:",
		"  ret 456",
		"}",
		NULL
	};
	static const char *const constant_zero_expected[] = {
		"0: J b1",
		"1: LI %a0, $200",
		"1: RET mask=1",
		NULL
	};
	static const char *const constant_sign_expected[] = {
		"0: J b1",
		"1: LI %a0, $-56",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;

	/* Every 8-bit operation that can leave the range is put back with a shift pair; the arithmetic shift right and the bit operations keep the range; the logical shift right shifts the zero extension. */
	expect_function("operations", ir, "f", expected);

	/* An unsigned char return is zero-extended into a0, a signed or plain one is returned as it is. */
	fixture_parse(&fx, return_ir);
	if (fx.parsed) {
		fixture_function(&fx, "f")->ret_ext = IR_EXT_ZERO;
		fixture_lower(&fx, "f");
		compare_lowered("return zero", &fx, zero_expected);
	}

	fixture_close(&fx);

	fixture_parse(&fx, return_ir);
	if (fx.parsed) {
		fixture_function(&fx, "f")->ret_ext = IR_EXT_SIGN;
		fixture_lower(&fx, "f");
		compare_lowered("return sign", &fx, sign_expected);
	}

	fixture_close(&fx);

	/* A constant return is the extended constant. */
	fixture_parse(&fx, constant_ir);
	if (fx.parsed) {
		fixture_function(&fx, "f")->ret_ext = IR_EXT_ZERO;
		fixture_lower(&fx, "f");
		compare_lowered("constant zero", &fx, constant_zero_expected);
	}

	fixture_close(&fx);

	fixture_parse(&fx, constant_ir);
	if (fx.parsed) {
		fixture_function(&fx, "f")->ret_ext = IR_EXT_SIGN;
		fixture_lower(&fx, "f");
		compare_lowered("constant sign", &fx, constant_sign_expected);
	}

	fixture_close(&fx);
}

/* Checks rv lower sdiv rem widths: the signed forms of each width; narrow values divide as the canonical registers they are. */
static void
test_rv_lower_sdiv_rem_widths(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i32 v3, i32 v4, i16 v5, i16 v6) -> i64 {",
		"b0:",
		"  v7 = sdiv.i64 v1, v2",
		"  v8 = srem.i64 v1, v2",
		"  v9 = sdiv.i32 v3, v4",
		"  v10 = srem.i32 v3, v4",
		"  v11 = sdiv.i16 v5, v6",
		"  v12 = srem.i16 v5, v6",
		"  v13 = sdiv.i32 v3, 7",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: MV v3, %a3",
		"0: MV v4, %a4",
		"0: SLLI v4, v4, $48",
		"0: SRAI v4, v4, $48",
		"0: MV v5, %a5",
		"0: SLLI v5, v5, $48",
		"0: SRAI v5, v5, $48",
		"0: J b1",
		"1: DIV v6, v0, v1",
		"1: REM v7, v0, v1",
		"1: DIVW v8, v2, v3",
		"1: REMW v9, v2, v3",
		"1: DIV v10, v4, v5",
		"1: SLLI v10, v10, $48",
		"1: SRAI v10, v10, $48",
		"1: REM v11, v4, v5",
		"1: SLLI v11, v11, $48",
		"1: SRAI v11, v11, $48",
		"1: LI v13, $7",
		"1: DIVW v12, v2, v13",
		"1: MV %a0, v6",
		"1: RET mask=1",
		NULL
	};

	/* 64-bit uses div and rem, 32-bit the W forms, 16-bit the 64-bit forms on the canonical registers followed by the shift pair; a constant divisor is in a register. */
	expect_function("signed", ir, "f", expected);
}

/* Checks rv lower udiv i8 zext: narrow unsigned operands are zero-extended first, since the canonical form has the sign bits set. */
static void
test_rv_lower_udiv_i8_zext(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i8 v2, i32 v3, i64 v4) -> i64 {",
		"b0:",
		"  v5 = udiv.i8 v1, v2",
		"  v6 = urem.i8 v1, v2",
		"  v7 = udiv.i32 v3, 10",
		"  v8 = urem.i32 v3, v3",
		"  v9 = udiv.i64 v4, v4",
		"  v10 = urem.i64 v4, 3",
		"  v11 = udiv.i8 v1, 201",
		"  ret v9",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: SLLI v0, v0, $56",
		"0: SRAI v0, v0, $56",
		"0: MV v1, %a1",
		"0: SLLI v1, v1, $56",
		"0: SRAI v1, v1, $56",
		"0: MV v2, %a2",
		"0: MV v3, %a3",
		"0: J b1",
		"1: ANDI v11, v0, $255",
		"1: ANDI v12, v1, $255",
		"1: DIVU v4, v11, v12",
		"1: SLLI v4, v4, $56",
		"1: SRAI v4, v4, $56",
		"1: ANDI v13, v0, $255",
		"1: ANDI v14, v1, $255",
		"1: REMU v5, v13, v14",
		"1: SLLI v5, v5, $56",
		"1: SRAI v5, v5, $56",
		"1: LI v15, $10",
		"1: DIVUW v6, v2, v15",
		"1: REMUW v7, v2, v2",
		"1: DIVU v8, v3, v3",
		"1: LI v16, $3",
		"1: REMU v9, v3, v16",
		"1: ANDI v17, v0, $255",
		"1: LI v18, $201",
		"1: DIVU v10, v17, v18",
		"1: SLLI v10, v10, $56",
		"1: SRAI v10, v10, $56",
		"1: MV %a0, v8",
		"1: RET mask=1",
		NULL
	};

	static const char *const sixteen_ir[] = {
		"func $g global (i16 v1, i16 v2) -> i16 {",
		"b0:",
		"  v3 = udiv.i16 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const sixteen_expected[] = {
		"0: MV v0, %a0",
		"0: SLLI v0, v0, $48",
		"0: SRAI v0, v0, $48",
		"0: MV v1, %a1",
		"0: SLLI v1, v1, $48",
		"0: SRAI v1, v1, $48",
		"0: J b1",
		"1: SLLI v3, v0, $48",
		"1: SRLI v3, v3, $48",
		"1: SLLI v4, v1, $48",
		"1: SRLI v4, v4, $48",
		"1: DIVU v2, v3, v4",
		"1: SLLI v2, v2, $48",
		"1: SRAI v2, v2, $48",
		"1: MV %a0, v2",
		"1: RET mask=1",
		NULL
	};

	/* An 8-bit operand is masked to its low byte, a constant is zero-extended at compile time, 32-bit uses the unsigned W forms and 64-bit the plain ones. */
	expect_function("unsigned", ir, "f", expected);

	/* A 16-bit operand is shifted to the top of the register and back down with zeros. */
	expect_function("unsigned 16 bits", sixteen_ir, "g", sixteen_expected);
}

/* Checks rv lower shifts: register and constant counts at each width, counts reduced to the width, and the zero extension of a narrow logical shift. */
static void
test_rv_lower_shifts(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2, i8 v3, i64 v4) -> i64 {",
		"b0:",
		"  v5 = shl.i64 v1, v4",
		"  v6 = shl.i64 v1, 3",
		"  v7 = lshr.i64 v1, 67",
		"  v8 = ashr.i64 v1, v4",
		"  v9 = shl.i32 v2, v2",
		"  v10 = lshr.i32 v2, 5",
		"  v11 = ashr.i32 v2, 40",
		"  v12 = shl.i8 v3, v3",
		"  v13 = lshr.i8 v3, v3",
		"  v14 = ashr.i8 v3, 2",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: SLLI v2, v2, $56",
		"0: SRAI v2, v2, $56",
		"0: MV v3, %a3",
		"0: J b1",
		"1: SLL v4, v0, v3",
		"1: SLLI v5, v0, $3",
		"1: SRLI v6, v0, $3",
		"1: SRA v7, v0, v3",
		"1: SLLW v8, v1, v1",
		"1: SRLIW v9, v1, $5",
		"1: SRAIW v10, v1, $8",
		"1: SLL v11, v2, v2",
		"1: SLLI v11, v11, $56",
		"1: SRAI v11, v11, $56",
		"1: ANDI v14, v2, $255",
		"1: SRL v12, v14, v2",
		"1: SLLI v12, v12, $56",
		"1: SRAI v12, v12, $56",
		"1: SRAI v13, v2, $2",
		"1: MV %a0, v4",
		"1: RET mask=1",
		NULL
	};

	/* A constant count is reduced to 63 (or 31 in the W forms); a narrow left shift is put back, a narrow arithmetic shift is not. */
	expect_function("shifts", ir, "f", expected);
}

/* Checks rv lower icmp all conditions: the ten conditions as values, and the immediate forms of the compares. */
static void
test_rv_lower_icmp_all_conditions(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.eq.i32 v1, v2",
		"  v4 = icmp.ne.i32 v1, v2",
		"  v5 = icmp.slt.i32 v1, v2",
		"  v6 = icmp.sle.i32 v1, v2",
		"  v7 = icmp.sgt.i32 v1, v2",
		"  v8 = icmp.sge.i32 v1, v2",
		"  v9 = icmp.ult.i32 v1, v2",
		"  v10 = icmp.ule.i32 v1, v2",
		"  v11 = icmp.ugt.i32 v1, v2",
		"  v12 = icmp.uge.i32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: SUB v12, v0, v1",
		"1: SLTIU v2, v12, $1",
		"1: SUB v13, v0, v1",
		"1: SLTU v3, %zero, v13",
		"1: SLT v4, v0, v1",
		"1: SLT v5, v1, v0",
		"1: XORI v5, v5, $1",
		"1: SLT v6, v1, v0",
		"1: SLT v7, v0, v1",
		"1: XORI v7, v7, $1",
		"1: SLTU v8, v0, v1",
		"1: SLTU v9, v1, v0",
		"1: XORI v9, v9, $1",
		"1: SLTU v10, v1, v0",
		"1: SLTU v11, v0, v1",
		"1: XORI v11, v11, $1",
		"1: MV %a0, v2",
		"1: RET mask=1",
		NULL
	};
	static const char *const immediate_ir[] = {
		"func $g global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.slt.i64 v1, 100",
		"  v3 = icmp.ult.i64 v1, 100",
		"  v4 = icmp.sge.i64 v1, -1",
		"  v5 = icmp.slt.i64 v1, 5000",
		"  v6 = icmp.sgt.i64 v1, 5",
		"  v7 = icmp.eq.i64 v1, 0",
		"  v8 = icmp.slt.i64 7, v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const immediate_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SLTI v1, v0, $100",
		"1: SLTIU v2, v0, $100",
		"1: SLTI v3, v0, $-1",
		"1: XORI v3, v3, $1",
		"1: LI v8, $5000",
		"1: SLT v4, v0, v8",
		"1: LI v9, $5",
		"1: SLT v5, v9, v0",
		"1: SUB v10, v0, %zero",
		"1: SLTIU v6, v10, $1",
		"1: LI v11, $7",
		"1: SLT v7, v11, v0",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};

	/* Equal is a zero difference, not equal a nonzero one; less than is slt; the others swap the operands and invert the result as their meaning needs. */
	expect_function("conditions", ir, "f", expected);

	/* A second operand that fits 12 bits is the immediate form of less than; every other constant is in a register first. */
	expect_function("immediates", immediate_ir, "g", immediate_expected);
}

/* Checks rv lower icmp fused branch: one conditional branch, with the operands swapped for the four conditions that have no instruction. */
static void
test_rv_lower_icmp_fused_branch(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  v4 = icmp.sgt.i32 v1, v2",
		"  cbr v4, b1, b3",
		"b3:",
		"  v5 = icmp.sle.i32 v1, v2",
		"  cbr v5, b1, b4",
		"b4:",
		"  v6 = icmp.sge.i32 v1, v2",
		"  cbr v6, b1, b5",
		"b5:",
		"  v7 = icmp.ult.i32 v1, v2",
		"  cbr v7, b1, b6",
		"b6:",
		"  v8 = icmp.ugt.i32 v1, v2",
		"  cbr v8, b1, b7",
		"b7:",
		"  v9 = icmp.ule.i32 v1, v2",
		"  cbr v9, b1, b8",
		"b8:",
		"  v10 = icmp.uge.i32 v1, v2",
		"  cbr v10, b1, b9",
		"b9:",
		"  v11 = icmp.eq.i32 v1, v2",
		"  cbr v11, b1, b10",
		"b10:",
		"  v12 = icmp.ne.i32 v1, v2",
		"  cbr v12, b1, b11",
		"b11:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: BCC LT, v0, v1, b2",
		"1: J b3",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: BCC LT, v1, v0, b2",
		"3: J b4",
		"4: BCC GE, v1, v0, b2",
		"4: J b5",
		"5: BCC GE, v0, v1, b2",
		"5: J b6",
		"6: BCC LTU, v0, v1, b2",
		"6: J b7",
		"7: BCC LTU, v1, v0, b2",
		"7: J b8",
		"8: BCC GEU, v1, v0, b2",
		"8: J b9",
		"9: BCC GEU, v0, v1, b2",
		"9: J b10",
		"10: BCC EQ, v0, v1, b2",
		"10: J b11",
		"11: BCC NE, v0, v1, b2",
		"11: J b12",
		"12: LI %a0, $0",
		"12: RET mask=1",
		NULL
	};
	static const char *const zero_ir[] = {
		"func $g global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.ne.i32 v1, 0",
		"  cbr v2, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const zero_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: BCC NE, v0, %zero, b2",
		"1: J b3",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LI %a0, $2",
		"3: RET mask=1",
		NULL
	};
	static const char *const shared_ir[] = {
		"func $h global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const shared_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: SLT v2, v0, v1",
		"1: BCC NE, v2, %zero, b2",
		"1: J b3",
		"2: MV %a0, v2",
		"2: RET mask=1",
		"3: LI %a0, $0",
		"3: RET mask=1",
		NULL
	};
	static const char *const other_ir[] = {
		"func $w global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i32 v1, v2",
		"  cbr v1, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const other_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: SLT v2, v0, v1",
		"1: BCC NE, v0, %zero, b2",
		"1: J b3",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LI %a0, $2",
		"3: RET mask=1",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $k global () -> i32 {",
		"b0:",
		"  cbr 1, b2, b1",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		"func $j global () -> i32 {",
		"b0:",
		"  cbr 0, b2, b1",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: J b1",
		"1: J b3",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LI %a0, $2",
		"3: RET mask=1",
		NULL
	};
	static const char *const constant_false_expected[] = {
		"0: J b1",
		"1: J b2",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LI %a0, $2",
		"3: RET mask=1",
		NULL
	};
	static const char *const value_ir[] = {
		"func $u global (i32 v1) -> void {",
		"b0:",
		"  cbr v1, b1, b2",
		"b1:",
		"  unreachable",
		"b2:",
		"  ret",
		"}",
		NULL
	};
	static const char *const value_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: BCC NE, v0, %zero, b2",
		"1: J b3",
		"2: J b2",
		"3: RET mask=0",
		NULL
	};

	/* The compare and its branch are one branch; the branch for greater than reads the operands the other way round, and so for the three others. */
	expect_function("fused", ir, "f", expected);

	/* A constant second operand of zero is the zero register. */
	expect_function("zero", zero_ir, "g", zero_expected);

	/* A comparison whose value is used again keeps its register, and the branch tests it against zero. */
	expect_function("shared result", shared_ir, "h", shared_expected);

	/* A branch on another value than the comparison's result is not fused with it. */
	expect_function("other condition", other_ir, "w", other_expected);

	/* A branch on a constant is a jump, and an unreachable block jumps to itself so that it has a terminator. */
	expect_function("constant condition", constant_ir, "k", constant_expected);
	expect_function("constant false condition", constant_ir, "j", constant_false_expected);
	expect_function("value and unreachable", value_ir, "u", value_expected);
}

/* Checks rv lower sext zext trunc: the extensions and the truncation, with constants converted at compile time. */
static void
test_rv_lower_sext_zext_trunc(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i32 v2, i64 v3) -> i64 {",
		"b0:",
		"  v4 = sext.i64.i32 v2",
		"  v5 = zext.i64.i32 v2",
		"  v6 = zext.i32.i8 v1",
		"  v7 = trunc.i32.i64 v3",
		"  v8 = sext.i32.i8 v1",
		"  v9 = zext.i16.i8 v1",
		"  v10 = zext.i32.i8 255",
		"  v11 = sext.i64.i16 -2",
		"  v12 = trunc.i8.i32 0x1234",
		"  v13 = zext.i64.i8 v1",
		"  v14 = trunc.i16.i64 v3",
		"  v15 = const.i64 0x123456789",
		"  v16 = const.i32 -1",
		"  v17 = const.i8 200",
		"  v18 = const.i32 0x12345678",
		"  v19 = const.i16 0x5678",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: SLLI v0, v0, $56",
		"0: SRAI v0, v0, $56",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: J b1",
		"1: MV v3, v1",
		"1: SLLI v4, v1, $32",
		"1: SRLI v4, v4, $32",
		"1: ANDI v5, v0, $255",
		"1: ADDIW v6, v2, $0",
		"1: MV v7, v0",
		"1: ANDI v8, v0, $255",
		"1: LI v9, $255",
		"1: LI v10, $-2",
		"1: LI v11, $52",
		"1: ANDI v12, v0, $255",
		"1: SLLI v13, v2, $48",
		"1: SRAI v13, v13, $48",
		"1: LI v14, $4886718345",
		"1: LI v15, $-1",
		"1: LI v16, $-56",
		"1: LI v17, $305419896",
		"1: LI v18, $22136",
		"1: MV %a0, v3",
		"1: RET mask=1",
		NULL
	};

	/* A sign extension is a move, since narrow values are kept sign-extended; a zero extension clears the bits above the source; a truncation is the canonical form of the narrower type. */
	expect_function("conversions", ir, "f", expected);
}

/* Checks rv lower load store sizes: each size, constants, and addresses of slots folded into the access. */
static void
test_rv_lower_load_store_sizes(void)
{
	static const char *const integer_ir[] = {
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
		"  store.i64 [v1+40], 0x100000000 align 8",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const integer_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LB v1, [v0+0].1",
		"1: LH v2, [v0+2].2",
		"1: LW v3, [v0+4].4",
		"1: LD v4, [v0+8].8",
		"1: LI v5, $7",
		"1: SB [v0+16].1, v5",
		"1: SH [v0+18].2, v2",
		"1: SW [v0+20].4, v3",
		"1: SD [v0+24].8, v4",
		"1: SD [v0+32].8, %zero",
		"1: LI v6, $4294967296",
		"1: SD [v0+40].8, v6",
		"1: MV %a0, v4",
		"1: RET mask=1",
		NULL
	};
	static const char *const folded_ir[] = {
		"func $h global () -> i32 {",
		"  slot s0 size 16 align 4 local",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = load.i32 [v1+4] align 4",
		"  v3 = slotaddr s0",
		"  v4 = load.i32 [v3+0] align 4",
		"  v5 = add.i32 v4, 1",
		"  store.i32 [v3+4], v5 align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const folded_expected[] = {
		"0: J b1",
		"1: LW v1, [slot0+4].4",
		"1: SLOTADDR v2, [slot0+0].8",
		"1: LW v3, [v2+0].4",
		"1: ADDIW v4, v3, $1",
		"1: SW [v2+4].4, v4",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};
	static const char *const redefined_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = load.i32 [v1+0] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const redefined_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SLOTADDR v0, [slot0+0].8",
		"1: LW v1, [v0+0].4",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};
	static const char *const other_block_ir[] = {
		"func $h global () -> i32 {",
		"  slot s0 size 4 align 4 local",
		"b0:",
		"  v1 = slotaddr s0",
		"  br b1",
		"b1:",
		"  v2 = load.i32 [v1+0] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const other_block_expected[] = {
		"0: J b1",
		"1: SLOTADDR v0, [slot0+0].8",
		"1: J b2",
		"2: LW v1, [v0+0].4",
		"2: MV %a0, v1",
		"2: RET mask=1",
		NULL
	};

	/* A register that is a parameter and is also defined as the address of a slot may hold either: its address is not folded. */
	expect_function("redefined parameter", redefined_ir, "f", redefined_expected);

	/* Each integer size is one load or store of that size, extending the sign; a zero is the zero register and any other constant is in a register. */
	expect_function("integers", integer_ir, "f", integer_expected);

	/* The address of a slot that is used once, by an access in its own block, is part of the access; one used twice is made once. */
	expect_function("folded addresses", folded_ir, "h", folded_expected);
	expect_function("address used in another block", other_block_ir, "h", other_block_expected);
}

/* Checks rv lower misaligned access: a load or store aligned to less than its size is made of pieces no wider than the alignment. */
static void
test_rv_lower_misaligned_access(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, f64 v3, f32 v4) -> i32 {",
		"b0:",
		"  v5 = load.i32 [v1+2] align 2",
		"  store.i64 [v1+8], v2 align 4",
		"  v6 = load.f64 [v1+16] align 4",
		"  store.f32 [v1+1], v4 align 1",
		"  store.f64 [v1+24], v6 align 2",
		"  v7 = load.i16 [v1+1] align 1",
		"  store.i16 [v1+40], v7 align 2",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: FMV_D v2, %fa0",
		"0: FMV_S v3, %fa1",
		"0: J b1",
		"1: LHU v4, [v0+2].2",
		"1: LHU v7, [v0+4].2",
		"1: SLLI v7, v7, $16",
		"1: OR v4, v4, v7",
		"1: ADDIW v4, v4, $0",
		"1: SW [v0+8].4, v1",
		"1: SRLI v8, v1, $32",
		"1: SW [v0+12].4, v8",
		"1: LWU v9, [v0+16].4",
		"1: LWU v10, [v0+20].4",
		"1: SLLI v10, v10, $32",
		"1: OR v9, v9, v10",
		"1: FMV_D_X v5, v9",
		"1: FMV_X_W v11, v3",
		"1: SB [v0+1].1, v11",
		"1: SRLI v12, v11, $8",
		"1: SB [v0+2].1, v12",
		"1: SRLI v13, v11, $16",
		"1: SB [v0+3].1, v13",
		"1: SRLI v14, v11, $24",
		"1: SB [v0+4].1, v14",
		"1: FMV_X_D v15, v5",
		"1: SH [v0+24].2, v15",
		"1: SRLI v16, v15, $16",
		"1: SH [v0+26].2, v16",
		"1: SRLI v17, v15, $32",
		"1: SH [v0+28].2, v17",
		"1: SRLI v18, v15, $48",
		"1: SH [v0+30].2, v18",
		"1: LBU v6, [v0+1].1",
		"1: LBU v19, [v0+2].1",
		"1: SLLI v19, v19, $8",
		"1: OR v6, v6, v19",
		"1: SLLI v6, v6, $48",
		"1: SRAI v6, v6, $48",
		"1: SH [v0+40].2, v6",
		"1: MV %a0, v4",
		"1: RET mask=1",
		NULL
	};

	/* The pieces are put together little end first and extended as a load of the type would; a floating value goes through an integer register. */
	expect_function("misaligned access", ir, "f", expected);
}

/* Checks rv lower misaligned parts: the parts of an aggregate of low alignment in registers and on the stack are read and written in pieces no wider than the alignment. */
static void
test_rv_lower_misaligned_parts(void)
{
	static const char *const ir[] = {
		"agg A0 size 9 align 1 leaves 0:i8 1:f64",
		"declare func $g",
		"func $p global (blk A0 s0) -> void {",
		"  slot s0 size 9 align 1 taken",
		"b0:",
		"  ret",
		"}",
		"func $r global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		"func $a global (i64 v1) -> void {",
		"b0:",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		"func $c global (i64 v1) -> void {",
		"b0:",
		"  call.blk $g() ret A0 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const zero_ir[] = {
		"func $z global (i64 v1) -> void {",
		"b0:",
		"  store.i32 [v1+1], 0 align 1",
		"  ret",
		"}",
		NULL
	};
	static const char *const zero_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SB [v0+1].1, %zero",
		"1: SB [v0+2].1, %zero",
		"1: SB [v0+3].1, %zero",
		"1: SB [v0+4].1, %zero",
		"1: RET mask=0",
		NULL
	};
	static const char *const stack_ir[] = {
		"agg A0 size 12 align 4 leaves 0:i32 4:i32 8:i32",
		"agg A1 size 12 align 2 leaves 0:i16 2:i16 4:i16 6:i16 8:i16 10:i16",
		"func $whole global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, blk A0 s0) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  ret",
		"}",
		"func $split global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, blk A1 s0) -> void {",
		"  slot s0 size 12 align 2 taken",
		"b0:",
		"  ret",
		"}",
		"declare func $g",
		"func $call global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  call.void $g(i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, blk A1 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const param_expected[] = {
		"0: SB [slot0+0].1, %a0",
		"0: FMV_X_D v0, %fa0",
		"0: SB [slot0+1].1, v0",
		"0: SRLI v1, v0, $8",
		"0: SB [slot0+2].1, v1",
		"0: SRLI v2, v0, $16",
		"0: SB [slot0+3].1, v2",
		"0: SRLI v3, v0, $24",
		"0: SB [slot0+4].1, v3",
		"0: SRLI v4, v0, $32",
		"0: SB [slot0+5].1, v4",
		"0: SRLI v5, v0, $40",
		"0: SB [slot0+6].1, v5",
		"0: SRLI v6, v0, $48",
		"0: SB [slot0+7].1, v6",
		"0: SRLI v7, v0, $56",
		"0: SB [slot0+8].1, v7",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const return_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LBU %a0, [v0+0].1",
		"1: LBU v1, [v0+1].1",
		"1: LBU v2, [v0+2].1",
		"1: SLLI v2, v2, $8",
		"1: OR v1, v1, v2",
		"1: LBU v3, [v0+3].1",
		"1: SLLI v3, v3, $16",
		"1: OR v1, v1, v3",
		"1: LBU v4, [v0+4].1",
		"1: SLLI v4, v4, $24",
		"1: OR v1, v1, v4",
		"1: LBU v5, [v0+5].1",
		"1: SLLI v5, v5, $32",
		"1: OR v1, v1, v5",
		"1: LBU v6, [v0+6].1",
		"1: SLLI v6, v6, $40",
		"1: OR v1, v1, v6",
		"1: LBU v7, [v0+7].1",
		"1: SLLI v7, v7, $48",
		"1: OR v1, v1, v7",
		"1: LBU v8, [v0+8].1",
		"1: SLLI v8, v8, $56",
		"1: OR v1, v1, v8",
		"1: FMV_D_X %fa0, v1",
		"1: RET mask=5",
		NULL
	};
	static const char *const argument_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LBU %a0, [v0+0].1",
		"1: LBU v1, [v0+1].1",
		"1: LBU v2, [v0+2].1",
		"1: SLLI v2, v2, $8",
		"1: OR v1, v1, v2",
		"1: LBU v3, [v0+3].1",
		"1: SLLI v3, v3, $16",
		"1: OR v1, v1, v3",
		"1: LBU v4, [v0+4].1",
		"1: SLLI v4, v4, $24",
		"1: OR v1, v1, v4",
		"1: LBU v5, [v0+5].1",
		"1: SLLI v5, v5, $32",
		"1: OR v1, v1, v5",
		"1: LBU v6, [v0+6].1",
		"1: SLLI v6, v6, $40",
		"1: OR v1, v1, v6",
		"1: LBU v7, [v0+7].1",
		"1: SLLI v7, v7, $48",
		"1: OR v1, v1, v7",
		"1: LBU v8, [v0+8].1",
		"1: SLLI v8, v8, $56",
		"1: OR v1, v1, v8",
		"1: FMV_D_X %fa0, v1",
		"1: CALL $g call, {gp=1 fp=1 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const result_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: CALL $g call, {gp=0 fp=0 stack=0}",
		"1: SB [v0+0].1, %a0",
		"1: FMV_X_D v1, %fa0",
		"1: SB [v0+1].1, v1",
		"1: SRLI v2, v1, $8",
		"1: SB [v0+2].1, v2",
		"1: SRLI v3, v1, $16",
		"1: SB [v0+3].1, v3",
		"1: SRLI v4, v1, $24",
		"1: SB [v0+4].1, v4",
		"1: SRLI v5, v1, $32",
		"1: SB [v0+5].1, v5",
		"1: SRLI v6, v1, $40",
		"1: SB [v0+6].1, v6",
		"1: SRLI v7, v1, $48",
		"1: SB [v0+7].1, v7",
		"1: SRLI v8, v1, $56",
		"1: SB [v0+8].1, v8",
		"1: RET mask=0",
		NULL
	};
	static const char *const whole_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: MV v3, %a3",
		"0: MV v4, %a4",
		"0: MV v5, %a5",
		"0: MV v6, %a6",
		"0: MV v7, %a7",
		"0: LW v8, [%s0+0].4",
		"0: SW [slot0+0].4, v8",
		"0: LW v8, [%s0+4].4",
		"0: SW [slot0+4].4, v8",
		"0: LW v9, [%s0+8].4",
		"0: SW [slot0+8].4, v9",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const split_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: MV v3, %a3",
		"0: MV v4, %a4",
		"0: MV v5, %a5",
		"0: MV v6, %a6",
		"0: SH [slot0+0].2, %a7",
		"0: SRLI v7, %a7, $16",
		"0: SH [slot0+2].2, v7",
		"0: SRLI v8, %a7, $32",
		"0: SH [slot0+4].2, v8",
		"0: SRLI v9, %a7, $48",
		"0: SH [slot0+6].2, v9",
		"0: LH v10, [%s0+0].2",
		"0: SH [slot0+8].2, v10",
		"0: LH v10, [%s0+2].2",
		"0: SH [slot0+10].2, v10",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const call_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: LH v2, [v1+8].2",
		"1: SH [%sp+0].2, v2",
		"1: LH v2, [v1+10].2",
		"1: SH [%sp+2].2, v2",
		"1: MV %a0, v0",
		"1: MV %a1, v0",
		"1: MV %a2, v0",
		"1: MV %a3, v0",
		"1: MV %a4, v0",
		"1: MV %a5, v0",
		"1: MV %a6, v0",
		"1: LHU %a7, [v1+0].2",
		"1: LHU v3, [v1+2].2",
		"1: SLLI v3, v3, $16",
		"1: OR %a7, %a7, v3",
		"1: LHU v4, [v1+4].2",
		"1: SLLI v4, v4, $32",
		"1: OR %a7, %a7, v4",
		"1: LHU v5, [v1+6].2",
		"1: SLLI v5, v5, $48",
		"1: OR %a7, %a7, v5",
		"1: CALL $g call, {gp=8 fp=0 stack=16}",
		"1: RET mask=0",
		NULL
	};

	/* A floating part of a packed {char; double} is put together in an integer register a byte at a time and moved to or from fa0. */
	expect_function("packed parameter", ir, "p", param_expected);
	expect_function("packed return", ir, "r", return_expected);
	expect_function("packed argument", ir, "a", argument_expected);
	expect_function("packed result", ir, "c", result_expected);

	/* Zero is stored from the zero register in every piece, with no shift. */
	expect_function("zero in pieces", zero_ir, "z", zero_expected);

	/* A parameter that came on the stack is copied to its slot in pieces of the alignment its offset in the object keeps. */
	expect_function("parameter on the stack", stack_ir, "whole", whole_expected);
	expect_function("parameter split to the stack", stack_ir, "split", split_expected);
	expect_function("argument split to the stack", stack_ir, "call", call_expected);
}

/* Checks rv lower large offset: a displacement that does not fit 12 bits is added to the base in a register. */
static void
test_rv_lower_large_offset(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = load.i64 [v1+2047] align 8",
		"  v3 = load.i64 [v1+2048] align 8",
		"  v4 = load.i64 [v1-2048] align 8",
		"  v5 = load.i64 [v1-2049] align 8",
		"  store.i64 [v1+4294967296], v2 align 8",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = load.i32 [4096+8] align 4",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: J b1",
		"1: LI v1, $4096",
		"1: LW v0, [v1+8].4",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LD v1, [v0+2047].8",
		"1: LI v5, $2048",
		"1: ADD v5, v0, v5",
		"1: LD v2, [v5+0].8",
		"1: LD v3, [v0-2048].8",
		"1: LI v6, $-2049",
		"1: ADD v6, v0, v6",
		"1: LD v4, [v6+0].8",
		"1: LI v7, $4294967296",
		"1: ADD v7, v0, v7",
		"1: SD [v7+0].8, v1",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};

	/* 2047 and -2048 are the ends of the displacement; one past them the offset is added in a register. */
	expect_function("offsets", ir, "f", expected);

	/* A constant address is made in a register. */
	expect_function("constant address", constant_ir, "f", constant_expected);
}

/* Checks rv lower global local vs got: a bound symbol is one pc-relative pair; any other goes through the GOT. */
static void
test_rv_lower_global_local_vs_got(void)
{
	static const char *const ir[] = {
		"object $local_data size 16 align 8 local zero",
		"object $hid size 8 align 8 global hidden zero",
		"declare object $ext",
		"object $prot size 8 align 8 global protected zero",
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
		"  v6 = copy.i64 $ext+16",
		"  v7 = globaladdr $prot",
		"  v8 = globaladdr $undef_hidden",
		"  v9 = globaladdr $ext+4096",
		"  v10 = globaladdr $undef_prot",
		"  v11 = globaladdr $undef_weak_hidden",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: J b1",
		"1: LA v0, $local_data+4 pcrel",
		"1: LA v1, $ext got",
		"1: ADDI v1, v1, $8",
		"1: LA v2, $hid pcrel",
		"1: LA v11, $local_data pcrel",
		"1: LW v3, [v11+0].4",
		"1: LA v12, $ext got",
		"1: LW v4, [v12+0].4",
		"1: LA v5, $ext got",
		"1: ADDI v5, v5, $16",
		"1: LA v6, $prot pcrel",
		"1: LA v7, $undef_hidden pcrel",
		"1: LA v8, $ext got",
		"1: LI v13, $4096",
		"1: ADD v8, v8, v13",
		"1: LA v9, $undef_prot got",
		"1: LA v10, $undef_weak_hidden got",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};

	static const char *const exported_ir[] = {
		"object $exp size 8 align 8 global zero",
		"object $intern size 8 align 8 global internal zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $exp",
		"  ret v1",
		"}",
		"func $g global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $intern",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const internal_expected[] = {
		"0: J b1",
		"1: LA v0, $intern pcrel",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};
	static const char *const exported_expected[] = {
		"0: J b1",
		"1: LA v0, $exp got",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};

	/* A symbol defined here (static, hidden or protected) is a pc-relative pair with its offset in the reference; any other is read from its GOT slot, and the offset is added to the loaded address. */
	expect_function("symbols", ir, "f", expected);

	/* A definition that is exported may be replaced at run time, so it is read from the GOT too. */
	expect_function("exported definition", exported_ir, "f", exported_expected);
	expect_function("internal visibility", exported_ir, "g", internal_expected);
}

/* Checks a call with 268 integer arguments: those whose place in the outgoing area is out of reach of a displacement go through an address register. */
static void
check_many_stack_arguments(void)
{
	char call_line[4000];
	const char *lines[8];
	struct fixture fx;
	const struct cg_inst *found;
	unsigned number;
	unsigned direct;
	unsigned computed;
	unsigned reachable;

	/* The call line has the 268 arguments. */
	strcpy(call_line, "  call.void $g(i32 v1");
	for (number = 1;
	     number < 268;
	     number++)
		strcat(call_line, ", i32 v1");

	strcat(call_line, ")");
	lines[0] = "declare func $g";
	lines[1] = "func $f global (i32 v1) -> void {";
	lines[2] = "b0:";
	lines[3] = call_line;
	lines[4] = "  ret";
	lines[5] = "}";
	lines[6] = NULL;

	fixture_parse(&fx, lines);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		/* The stores at 0 to 2040 are by the stack pointer; the four at 2048 to 2072 are by a register that adds the offset to it. */
		direct = 0;
		number = 0;
		while ((found = find_instruction(&fx.func, RV_SD, number)) != NULL) {
			if (found->op[0].u.mem.slot < 0 && found->op[0].u.mem.base == RV_SP) {
				CHECK_I64(found->op[0].u.mem.disp, 8 * (int64_t)direct);
				direct++;
			}

			number++;
		}

		computed = 0;
		number = 0;
		while ((found = find_instruction(&fx.func, RV_ADD, number)) != NULL) {
			if (found->op[1].u.reg == RV_SP)
				computed++;

			number++;
		}

		CHECK_U64(direct, 256);
		CHECK_U64(computed, 4);

		/* The four offsets are made in registers: 2048, 2056, 2064 and 2072. */
		reachable = 0;
		number = 0;
		while ((found = find_instruction(&fx.func, RV_LI, number)) != NULL) {
			if (found->op[1].u.imm >= 2048 && found->op[1].u.imm <= 2072 && (found->op[1].u.imm & 7) == 0)
				reachable++;

			number++;
		}

		CHECK_U64(reachable, 4);

		/* The call reads eight integer registers and the area is 2080 bytes. */
		found = find_instruction(&fx.func, RV_CALL, 0);
		CHECK(found != NULL);
		if (found != NULL)
			CHECK_U64((uint64_t)found->op[1].u.imm, 8 | (2080 << 8));
	}

	fixture_close(&fx);
}

/* Checks rv lower call direct: every call is by the call form of the symbol; arguments in registers, on the stack, and extended by the sign of their C type. */
static void
test_rv_lower_call_direct(void)
{
	static const char *const ir[] = {
		"declare func $ext",
		"func $loc local () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = call.i32 $ext(i32 v1)",
		"  call.void $loc()",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: MV %a0, v0",
		"1: CALL $ext call, {gp=1 fp=0 stack=0}",
		"1: MV v1, %a0",
		"1: CALL $loc call, {gp=0 fp=0 stack=0}",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};
	static const char *const stack_ir[] = {
		"declare func $g",
		"func $f global (i32 v1) -> void {",
		"b0:",
		"  call.void $g(i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const stack_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SD [%sp+0].8, v0",
		"1: SD [%sp+8].8, v0",
		"1: MV %a0, v0",
		"1: MV %a1, v0",
		"1: MV %a2, v0",
		"1: MV %a3, v0",
		"1: MV %a4, v0",
		"1: MV %a5, v0",
		"1: MV %a6, v0",
		"1: MV %a7, v0",
		"1: CALL $g call, {gp=8 fp=0 stack=16}",
		"1: RET mask=0",
		NULL
	};
	static const char *const extension_ir[] = {
		"declare func $g",
		"func $f global (i8 v1) -> void {",
		"b0:",
		"  call.void $g(i8 v1, i8 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const extension_expected[] = {
		"0: MV v0, %a0",
		"0: SLLI v0, v0, $56",
		"0: SRAI v0, v0, $56",
		"0: J b1",
		"1: ANDI v1, v0, $255",
		"1: MV %a0, v0",
		"1: MV %a1, v1",
		"1: CALL $g call, {gp=2 fp=0 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const narrow_ir[] = {
		"declare func $g",
		"func $f global (i32 v1) -> i8 {",
		"b0:",
		"  v2 = call.i8 $g(i32 v1)",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: MV %a0, v0",
		"1: CALL $g call, {gp=1 fp=0 stack=0}",
		"1: MV v1, %a0",
		"1: SLLI v1, v1, $56",
		"1: SRAI v1, v1, $56",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};
	static const enum ir_ext extensions[2] = { IR_EXT_SIGN, IR_EXT_ZERO };
	struct fixture fx;

	expect_function("direct", ir, "f", expected);

	/* A function that makes a call is marked, so that the frame keeps room for the outgoing arguments. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered)
		CHECK_U64(fx.func.has_calls, 1);

	fixture_close(&fx);

	/* The ninth and tenth integer arguments are stored in the outgoing area first, and the call reads eight registers. */
	expect_function("stack arguments", stack_ir, "f", stack_expected);

	/* The ninth and later arguments are in the outgoing area; one out of reach of a displacement is by an address register. */
	check_many_stack_arguments();

	/* A narrow result is put into the canonical form, since the callee extended it by the sign of its C type. */
	expect_function("narrow result", narrow_ir, "f", narrow_expected);

	/* A narrow argument is extended by the sign of its C type: the signed one is already, the unsigned one is masked. */
	fixture_parse(&fx, extension_ir);
	if (fx.parsed) {
		patch_call_extensions(&fx, extensions, 2);
		fixture_lower(&fx, "f");
		compare_lowered("narrow extensions", &fx, extension_expected);
	}

	fixture_close(&fx);
}

/* Checks rv lower call indirect: the callee in a register. */
static void
test_rv_lower_call_indirect(void)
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
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: MV %a0, v1",
		"1: CALLR v0, {gp=1 fp=0 stack=0}",
		"1: MV v2, %a0",
		"1: MV %a0, v2",
		"1: RET mask=1",
		NULL
	};

	expect_function("indirect", ir, "f", expected);
}

/* Checks rv lower call variadic: a double after the named arguments travels in an integer register, and a long double starts at an even register. */
static void
test_rv_lower_call_variadic(void)
{
	static const char *const ir[] = {
		"declare func $printf",
		"func $f global (i64 v1, f64 v2, i64 v3) -> i32 {",
		"b0:",
		"  v4 = call.i32 $printf(i64 v1, f64 v2, i64 v3) fixed 1 variadic",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: FMV_D v1, %fa0",
		"0: MV v2, %a1",
		"0: J b1",
		"1: MV %a0, v0",
		"1: FMV_X_D %a1, v1",
		"1: MV %a2, v2",
		"1: CALL $printf call, {gp=3 fp=0 stack=0}",
		"1: MV v3, %a0",
		"1: MV %a0, v3",
		"1: RET mask=1",
		NULL
	};
	static const char *const long_double_ir[] = {
		"declare func $g",
		"func $h global (i32 v1, f128 v2) -> void {",
		"b0:",
		"  call.void $g(i32 v1, f128 v2) fixed 1 variadic",
		"  ret",
		"}",
		NULL
	};
	static const char *const long_double_expected[] = {
		"0: MV v0, %a0",
		"0: SD [slot0+0].8, %a1",
		"0: SD [slot0+8].8, %a2",
		"0: J b1",
		"1: MV %a0, v0",
		"1: LD %a2, [slot0+0].8",
		"1: LD %a3, [slot0+8].8",
		"1: CALL $g call, {gp=4 fp=0 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const named_ir[] = {
		"declare func $g",
		"func $k global (i32 v1, f64 v2, f32 v3) -> void {",
		"b0:",
		"  call.void $g(i32 v1, f64 v2, f32 v3)",
		"  ret",
		"}",
		NULL
	};
	static const char *const named_expected[] = {
		"0: MV v0, %a0",
		"0: FMV_D v1, %fa0",
		"0: FMV_S v2, %fa1",
		"0: J b1",
		"1: MV %a0, v0",
		"1: FMV_D %fa0, v1",
		"1: FMV_S %fa1, v2",
		"1: CALL $g call, {gp=1 fp=2 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const floats_stack_ir[] = {
		"agg A0 size 24 align 8",
		"declare func $g",
		"func $k global (f64 v1, i64 v2, f32 v3) -> void {",
		"b0:",
		"  call.void $g(f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, i64 v2, i64 v2, i64 v2, i64 v2, i64 v2, i64 v2, i64 v2, i64 v2, f64 v1, f32 v3)",
		"  ret",
		"}",
		"func $m global (i64 v1) -> void {",
		"b0:",
		"  call.void $g(i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const floats_stack_expected[] = {
		"0: FMV_D v0, %fa0",
		"0: MV v1, %a0",
		"0: FMV_S v2, %fa1",
		"0: J b1",
		"1: FSD [%sp+0].8, v0",
		"1: FSW [%sp+8].4, v2",
		"1: FMV_D %fa0, v0",
		"1: FMV_D %fa1, v0",
		"1: FMV_D %fa2, v0",
		"1: FMV_D %fa3, v0",
		"1: FMV_D %fa4, v0",
		"1: FMV_D %fa5, v0",
		"1: FMV_D %fa6, v0",
		"1: FMV_D %fa7, v0",
		"1: MV %a0, v1",
		"1: MV %a1, v1",
		"1: MV %a2, v1",
		"1: MV %a3, v1",
		"1: MV %a4, v1",
		"1: MV %a5, v1",
		"1: MV %a6, v1",
		"1: MV %a7, v1",
		"1: CALL $g call, {gp=8 fp=8 stack=16}",
		"1: RET mask=0",
		NULL
	};
	static const char *const reference_stack_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LD v1, [v0+0].8",
		"1: SD [slot0+0].8, v1",
		"1: LD v1, [v0+8].8",
		"1: SD [slot0+8].8, v1",
		"1: LD v1, [v0+16].8",
		"1: SD [slot0+16].8, v1",
		"1: SLOTADDR v2, [slot0+0].8",
		"1: SD [%sp+0].8, v2",
		"1: MV %a0, v0",
		"1: MV %a1, v0",
		"1: MV %a2, v0",
		"1: MV %a3, v0",
		"1: MV %a4, v0",
		"1: MV %a5, v0",
		"1: MV %a6, v0",
		"1: MV %a7, v0",
		"1: CALL $g call, {gp=8 fp=0 stack=16}",
		"1: RET mask=0",
		NULL
	};
	static const char *const stack_param_ir[] = {
		"func $f global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, i64 v9, i64 v10, i64 v11, i64 v12, i64 v13, i64 v14, i64 v15, i64 v16, f64 v17, f32 v18) -> void {",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const stack_param_expected[] = {
		"0: FMV_D v0, %fa0",
		"0: FMV_D v1, %fa1",
		"0: FMV_D v2, %fa2",
		"0: FMV_D v3, %fa3",
		"0: FMV_D v4, %fa4",
		"0: FMV_D v5, %fa5",
		"0: FMV_D v6, %fa6",
		"0: FMV_D v7, %fa7",
		"0: MV v8, %a0",
		"0: MV v9, %a1",
		"0: MV v10, %a2",
		"0: MV v11, %a3",
		"0: MV v12, %a4",
		"0: MV v13, %a5",
		"0: MV v14, %a6",
		"0: MV v15, %a7",
		"0: FLD v16, [%s0+0].8",
		"0: FLW v17, [%s0+8].4",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const result_ir[] = {
		"declare func $g",
		"declare func $h",
		"func $f global () -> void {",
		"b0:",
		"  v1 = call.f128 $g()",
		"  v2 = call.f128 $g()",
		"  call.void $h(f128 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const result_expected[] = {
		"0: J b1",
		"1: CALL $g call, {gp=0 fp=0 stack=0}",
		"1: SD [slot0+0].8, %a0",
		"1: SD [slot0+8].8, %a1",
		"1: CALL $g call, {gp=0 fp=0 stack=0}",
		"1: LD %a0, [slot0+0].8",
		"1: LD %a1, [slot0+8].8",
		"1: CALL $h call, {gp=2 fp=0 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const double_ir[] = {
		"declare func $g",
		"func $f global (f64 v1) -> f64 {",
		"b0:",
		"  v2 = call.f64 $g(f64 v1)",
		"  ret v2",
		"}",
		"func $h global (f32 v1) -> f32 {",
		"b0:",
		"  v2 = call.f32 $g(f32 v1)",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: FMV_D v0, %fa0",
		"0: J b1",
		"1: FMV_D %fa0, v0",
		"1: CALL $g call, {gp=0 fp=1 stack=0}",
		"1: FMV_D v1, %fa0",
		"1: FMV_D %fa0, v1",
		"1: RET mask=4",
		NULL
	};
	static const char *const float_expected[] = {
		"0: FMV_S v0, %fa0",
		"0: J b1",
		"1: FMV_S %fa0, v0",
		"1: CALL $g call, {gp=0 fp=1 stack=0}",
		"1: FMV_S v1, %fa0",
		"1: FMV_S %fa0, v1",
		"1: RET mask=4",
		NULL
	};
	static const char *const stack_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"declare func $g",
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  call.void $g(i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, blk A0 v1)",
		"  ret",
		"}",
		"func $h global (i64 v1, f128 v2) -> void {",
		"b0:",
		"  call.void $g(i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, i64 v1, f128 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const stack_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LD v1, [v0+0].8",
		"1: SD [%sp+0].8, v1",
		"1: LD v2, [v0+8].8",
		"1: SD [%sp+8].8, v2",
		"1: MV %a0, v0",
		"1: MV %a1, v0",
		"1: MV %a2, v0",
		"1: MV %a3, v0",
		"1: MV %a4, v0",
		"1: MV %a5, v0",
		"1: MV %a6, v0",
		"1: MV %a7, v0",
		"1: CALL $g call, {gp=8 fp=0 stack=16}",
		"1: RET mask=0",
		NULL
	};
	static const char *const split_expected[] = {
		"0: MV v0, %a0",
		"0: SD [slot0+0].8, %a1",
		"0: SD [slot0+8].8, %a2",
		"0: J b1",
		"1: LD v1, [slot0+8].8",
		"1: SD [%sp+0].8, v1",
		"1: MV %a0, v0",
		"1: MV %a1, v0",
		"1: MV %a2, v0",
		"1: MV %a3, v0",
		"1: MV %a4, v0",
		"1: MV %a5, v0",
		"1: MV %a6, v0",
		"1: LD %a7, [slot0+0].8",
		"1: CALL $g call, {gp=8 fp=0 stack=16}",
		"1: RET mask=0",
		NULL
	};
	struct fixture fx;

	/* A variadic argument never uses a floating register, so the double is moved bit for bit into a1. */
	expect_function("variadic double", ir, "f", expected);

	/* A named long double is in a1 and a2 (no even rule); as a variadic argument it starts at a2, leaving a1 unused. */
	expect_function("variadic long double", long_double_ir, "h", long_double_expected);

	/* Named floating arguments use the floating registers. */
	expect_function("named floats", named_ir, "k", named_expected);

	/* A double and a float parameter that did not get a register are loaded from the stack. */
	expect_function("floats on the stack as parameters", stack_param_ir, "f", stack_param_expected);

	/* A long double result is stored into its slot when the value is used and dropped when it is not; as an argument it is two loads. */
	fixture_parse(&fx, result_ir);
	if (fx.parsed) {
		fixture_lower(&fx, "f");
		compare_lowered("long double results", &fx, result_expected);
		if (fx.lowered) {
			CHECK_U64(cg_slot_at(&fx.func, 0)->size, 16);
			CHECK_U64(cg_slot_at(&fx.func, 0)->align, 16);
			CHECK_U64(cg_slot_at(&fx.func, 1)->size, 16);
			CHECK_U64(cg_slot_at(&fx.func, 1)->align, 16);
		}
	}

	fixture_close(&fx);

	/* A double and a float result come from fa0 and are returned in fa0. */
	expect_function("double result", double_ir, "f", double_expected);
	expect_function("float result", double_ir, "h", float_expected);

	/* A double and a float that are out of registers are stored as they are; the address of a copy that is out of registers is stored as a word. */
	expect_function("floats on the stack", floats_stack_ir, "k", floats_stack_expected);
	expect_function("reference on the stack", floats_stack_ir, "m", reference_stack_expected);

	/* Arguments that are out of registers are copied to the stack by words: an aggregate whole, a long double by the word that is left. */
	expect_function("aggregate on the stack", stack_ir, "f", stack_expected);
	expect_function("long double split", stack_ir, "h", split_expected);
}

/* Checks rv lower call struct float int: an aggregate of one integer and one floating member in a0 and fa0, one that is too big by reference, and the same for parameters. */
static void
test_rv_lower_call_struct_float_int(void)
{
	static const char *const call_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:f64",
		"agg A1 size 24 align 8",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 16 align 8 taken",
		"  slot s1 size 24 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  call.void $g(blk A0 v1, blk A1 v2, i32 7)",
		"  ret",
		"}",
		NULL
	};
	static const char *const call_expected[] = {
		"0: J b1",
		"1: SLOTADDR v0, [slot0+0].8",
		"1: SLOTADDR v1, [slot1+0].8",
		"1: LI v2, $7",
		"1: LD v3, [v1+0].8",
		"1: SD [slot2+0].8, v3",
		"1: LD v3, [v1+8].8",
		"1: SD [slot2+8].8, v3",
		"1: LD v3, [v1+16].8",
		"1: SD [slot2+16].8, v3",
		"1: SLOTADDR v4, [slot2+0].8",
		"1: LD %a0, [v0+0].8",
		"1: FLD %fa0, [v0+8].8",
		"1: MV %a1, v4",
		"1: MV %a2, v2",
		"1: CALL $g call, {gp=3 fp=1 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const param_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:f64",
		"func $f global (blk A0 s0, i64 v1) -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const param_expected[] = {
		"0: SD [slot0+0].8, %a0",
		"0: FSD [slot0+8].8, %fa0",
		"0: MV v0, %a1",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const small_align_ir[] = {
		"agg A0 size 24 align 4",
		"declare func $g",
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const big_ir[] = {
		"agg A0 size 200 align 8",
		"declare func $g",
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const big_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SLOTADDR v1, [slot0+0].8",
		"1: LI v2, $200",
		"1: MV %a0, v1",
		"1: MV %a1, v0",
		"1: MV %a2, v2",
		"1: CALL $memcpy call, {gp=3 fp=0 stack=0}",
		"1: SLOTADDR v3, [slot0+0].8",
		"1: MV %a0, v3",
		"1: CALL $g call, {gp=1 fp=0 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const odd_call_ir[] = {
		"agg A0 size 1 align 1",
		"agg A1 size 2 align 1",
		"agg A2 size 3 align 1",
		"agg A3 size 5 align 1",
		"agg A4 size 6 align 1",
		"agg A5 size 7 align 1",
		"declare func $g",
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  call.void $g(blk A0 v1, blk A1 v1, blk A2 v1, blk A3 v1, blk A4 v1, blk A5 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const odd_call_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LBU %a0, [v0+0].1",
		"1: LBU %a1, [v0+0].1",
		"1: LBU v1, [v0+1].1",
		"1: SLLI v1, v1, $8",
		"1: OR %a1, %a1, v1",
		"1: LBU %a2, [v0+0].1",
		"1: LBU v2, [v0+1].1",
		"1: SLLI v2, v2, $8",
		"1: OR %a2, %a2, v2",
		"1: LBU v3, [v0+2].1",
		"1: SLLI v3, v3, $16",
		"1: OR %a2, %a2, v3",
		"1: LBU %a3, [v0+0].1",
		"1: LBU v4, [v0+1].1",
		"1: SLLI v4, v4, $8",
		"1: OR %a3, %a3, v4",
		"1: LBU v5, [v0+2].1",
		"1: SLLI v5, v5, $16",
		"1: OR %a3, %a3, v5",
		"1: LBU v6, [v0+3].1",
		"1: SLLI v6, v6, $24",
		"1: OR %a3, %a3, v6",
		"1: LBU v7, [v0+4].1",
		"1: SLLI v7, v7, $32",
		"1: OR %a3, %a3, v7",
		"1: LBU %a4, [v0+0].1",
		"1: LBU v8, [v0+1].1",
		"1: SLLI v8, v8, $8",
		"1: OR %a4, %a4, v8",
		"1: LBU v9, [v0+2].1",
		"1: SLLI v9, v9, $16",
		"1: OR %a4, %a4, v9",
		"1: LBU v10, [v0+3].1",
		"1: SLLI v10, v10, $24",
		"1: OR %a4, %a4, v10",
		"1: LBU v11, [v0+4].1",
		"1: SLLI v11, v11, $32",
		"1: OR %a4, %a4, v11",
		"1: LBU v12, [v0+5].1",
		"1: SLLI v12, v12, $40",
		"1: OR %a4, %a4, v12",
		"1: LBU %a5, [v0+0].1",
		"1: LBU v13, [v0+1].1",
		"1: SLLI v13, v13, $8",
		"1: OR %a5, %a5, v13",
		"1: LBU v14, [v0+2].1",
		"1: SLLI v14, v14, $16",
		"1: OR %a5, %a5, v14",
		"1: LBU v15, [v0+3].1",
		"1: SLLI v15, v15, $24",
		"1: OR %a5, %a5, v15",
		"1: LBU v16, [v0+4].1",
		"1: SLLI v16, v16, $32",
		"1: OR %a5, %a5, v16",
		"1: LBU v17, [v0+5].1",
		"1: SLLI v17, v17, $40",
		"1: OR %a5, %a5, v17",
		"1: LBU v18, [v0+6].1",
		"1: SLLI v18, v18, $48",
		"1: OR %a5, %a5, v18",
		"1: CALL $g call, {gp=6 fp=0 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const odd_param_ir[] = {
		"agg A0 size 3 align 1",
		"agg A1 size 5 align 1",
		"agg A2 size 6 align 1",
		"func $f global (blk A0 s0, blk A1 s1, blk A2 s2) -> void {",
		"  slot s0 size 3 align 1 taken",
		"  slot s1 size 5 align 1 taken",
		"  slot s2 size 6 align 1 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const odd_param_expected[] = {
		"0: SB [slot0+0].1, %a0",
		"0: SRLI v0, %a0, $8",
		"0: SB [slot0+1].1, v0",
		"0: SRLI v1, %a0, $16",
		"0: SB [slot0+2].1, v1",
		"0: SB [slot1+0].1, %a1",
		"0: SRLI v2, %a1, $8",
		"0: SB [slot1+1].1, v2",
		"0: SRLI v3, %a1, $16",
		"0: SB [slot1+2].1, v3",
		"0: SRLI v4, %a1, $24",
		"0: SB [slot1+3].1, v4",
		"0: SRLI v5, %a1, $32",
		"0: SB [slot1+4].1, v5",
		"0: SB [slot2+0].1, %a2",
		"0: SRLI v6, %a2, $8",
		"0: SB [slot2+1].1, v6",
		"0: SRLI v7, %a2, $16",
		"0: SB [slot2+2].1, v7",
		"0: SRLI v8, %a2, $24",
		"0: SB [slot2+3].1, v8",
		"0: SRLI v9, %a2, $32",
		"0: SB [slot2+4].1, v9",
		"0: SRLI v10, %a2, $40",
		"0: SB [slot2+5].1, v10",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const reference_ir[] = {
		"agg A0 size 24 align 8",
		"func $f global (blk A0 s0, i64 v1) -> void {",
		"  slot s0 size 24 align 8 taken",
		"b0:",
		"  ret",
		"}",
		"func $g global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, blk A0 s0) -> void {",
		"  slot s0 size 24 align 8 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const reference_register_expected[] = {
		"0: MV v1, %a0",
		"0: MV v0, %a1",
		"0: LD v2, [v1+0].8",
		"0: SD [slot0+0].8, v2",
		"0: LD v2, [v1+8].8",
		"0: SD [slot0+8].8, v2",
		"0: LD v2, [v1+16].8",
		"0: SD [slot0+16].8, v2",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const reference_stack_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: MV v3, %a3",
		"0: MV v4, %a4",
		"0: MV v5, %a5",
		"0: MV v6, %a6",
		"0: MV v7, %a7",
		"0: LD v8, [%s0+0].8",
		"0: LD v9, [v8+0].8",
		"0: SD [slot0+0].8, v9",
		"0: LD v9, [v8+8].8",
		"0: SD [slot0+8].8, v9",
		"0: LD v9, [v8+16].8",
		"0: SD [slot0+16].8, v9",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const stack_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"func $f global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, blk A0 s0) -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  ret",
		"}",
		"func $g global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, blk A0 s0) -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const split_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: MV v3, %a3",
		"0: MV v4, %a4",
		"0: MV v5, %a5",
		"0: MV v6, %a6",
		"0: SD [slot0+0].8, %a7",
		"0: LD v7, [%s0+0].8",
		"0: SD [slot0+8].8, v7",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const stack_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: MV v3, %a3",
		"0: MV v4, %a4",
		"0: MV v5, %a5",
		"0: MV v6, %a6",
		"0: MV v7, %a7",
		"0: LD v8, [%s0+0].8",
		"0: SD [slot0+0].8, v8",
		"0: LD v9, [%s0+8].8",
		"0: SD [slot0+8].8, v9",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const ints_ir[] = {
		"agg A0 size 12 align 4 leaves 0:i32 4:i32 8:i32",
		"agg A1 size 7 align 1",
		"func $f global (blk A0 s0, blk A1 s1) -> void {",
		"  slot s0 size 12 align 4 taken",
		"  slot s1 size 7 align 1 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const ints_expected[] = {
		"0: SW [slot0+0].4, %a0",
		"0: SRLI v0, %a0, $32",
		"0: SW [slot0+4].4, v0",
		"0: SW [slot0+8].4, %a1",
		"0: SB [slot1+0].1, %a2",
		"0: SRLI v1, %a2, $8",
		"0: SB [slot1+1].1, v1",
		"0: SRLI v2, %a2, $16",
		"0: SB [slot1+2].1, v2",
		"0: SRLI v3, %a2, $24",
		"0: SB [slot1+3].1, v3",
		"0: SRLI v4, %a2, $32",
		"0: SB [slot1+4].1, v4",
		"0: SRLI v5, %a2, $40",
		"0: SB [slot1+5].1, v5",
		"0: SRLI v6, %a2, $48",
		"0: SB [slot1+6].1, v6",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	struct fixture fx;

	/* A 16-byte aggregate with one register left is split: the first word in a7, the second on the stack; with none left both words are on the stack. */
	expect_function("parameter split", stack_ir, "f", split_expected);
	expect_function("parameter on the stack", stack_ir, "g", stack_expected);

	/* {long; double} travels in a0 and fa0; the 24-byte aggregate is copied and its address goes in a1. */
	expect_function("aggregates", call_ir, "f", call_expected);

	/* The copy of the big aggregate is in a slot of its size and of at least 8-byte alignment, which comes after the two slots of the function. */
	fixture_parse(&fx, call_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK_U64(cg_slot_count(&fx.func), 3);
		CHECK_U64(cg_slot_at(&fx.func, 2)->size, 24);
		CHECK_U64(cg_slot_at(&fx.func, 2)->align, 8);
	}

	fixture_close(&fx);

	/* As a parameter the two parts are stored into the slot of the aggregate. */
	expect_function("parameter float int", param_ir, "f", param_expected);

	/* The copy of an aggregate of 4-byte alignment is in a slot of 8-byte alignment. */
	fixture_parse(&fx, small_align_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK_U64(cg_slot_count(&fx.func), 1);
		CHECK_U64(cg_slot_at(&fx.func, 0)->size, 24);
		CHECK_U64(cg_slot_at(&fx.func, 0)->align, 8);
	}

	fixture_close(&fx);

	/* A copy of more than 128 bytes calls the library with the address of the slot made first. */
	expect_function("big reference", big_ir, "f", big_expected);

	/* Aggregates of odd sizes are loaded and stored in pieces that stay inside them. */
	expect_function("call with odd sizes", odd_call_ir, "f", odd_call_expected);
	expect_function("parameters with odd sizes", odd_param_ir, "f", odd_param_expected);

	/* An aggregate that came by reference is copied into the slot of the parameter, whether its address came in a register or on the stack. */
	expect_function("reference in a register", reference_ir, "f", reference_register_expected);
	expect_function("reference on the stack", reference_ir, "g", reference_stack_expected);

	/* An aggregate in two integer words writes only its own bytes: 12 bytes are a doubleword and a word, 7 bytes a word, a halfword and a byte. */
	expect_function("parameter integers", ints_ir, "f", ints_expected);

	/* The slot of an aggregate parameter is rounded up to a multiple of 8 bytes, since the registers fill it by doublewords. */
	fixture_parse(&fx, ints_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK_U64(cg_slot_at(&fx.func, 0)->size, 16);
		CHECK_U64(cg_slot_at(&fx.func, 1)->size, 8);
	}

	fixture_close(&fx);
}

/* Checks rv lower return struct hidden: a result in memory comes through the address in a0 and the others move up by one register; small aggregates return in registers. */
static void
test_rv_lower_return_struct_hidden(void)
{
	static const char *const callee_ir[] = {
		"agg A0 size 24 align 8",
		"func $f global (i64 v1, i32 v2) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const callee_expected[] = {
		"0: MV v2, %a0",
		"0: MV v0, %a1",
		"0: MV v1, %a2",
		"0: J b1",
		"1: LD v3, [v0+0].8",
		"1: SD [v2+0].8, v3",
		"1: LD v3, [v0+8].8",
		"1: SD [v2+8].8, v3",
		"1: LD v3, [v0+16].8",
		"1: SD [v2+16].8, v3",
		"1: RET mask=0",
		NULL
	};
	static const char *const caller_ir[] = {
		"agg A0 size 24 align 8",
		"declare func $g",
		"func $h global (i64 v1, i32 v2) -> void {",
		"b0:",
		"  call.blk $g(i32 v2) ret A0 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const caller_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: MV %a0, v0",
		"1: MV %a1, v1",
		"1: CALL $g call, {gp=2 fp=0 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const registers_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:f64",
		"agg A1 size 12 align 4 leaves 0:i32 4:i32 8:i32",
		"agg A2 size 16 align 8 leaves 0:f64 8:f64",
		"declare func $g",
		"func $t global (i64 v1) -> blk A2 {",
		"b0:",
		"  ret v1",
		"}",
		"func $r global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		"func $s global (i64 v1) -> blk A1 {",
		"b0:",
		"  ret v1",
		"}",
		"func $c global (i64 v1) -> void {",
		"b0:",
		"  call.blk $g() ret A0 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const float_int_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LD %a0, [v0+0].8",
		"1: FLD %fa0, [v0+8].8",
		"1: RET mask=5",
		NULL
	};
	static const char *const ints_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LWU %a0, [v0+0].4",
		"1: LWU v1, [v0+4].4",
		"1: SLLI v1, v1, $32",
		"1: OR %a0, %a0, v1",
		"1: LWU %a1, [v0+8].4",
		"1: RET mask=3",
		NULL
	};
	static const char *const floats_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: FLD %fa0, [v0+0].8",
		"1: FLD %fa1, [v0+8].8",
		"1: RET mask=12",
		NULL
	};
	static const char *const call_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: CALL $g call, {gp=0 fp=0 stack=0}",
		"1: SD [v0+0].8, %a0",
		"1: FSD [v0+8].8, %fa0",
		"1: RET mask=0",
		NULL
	};

	/* The caller's buffer gets the bytes of a result that is too big for registers, and the arguments start at a1. */
	expect_function("callee hidden", callee_ir, "f", callee_expected);

	/* The caller passes the address of the buffer in a0. */
	expect_function("caller hidden", caller_ir, "h", caller_expected);

	/* {long; double} comes back in a0 and fa0; a 12-byte aggregate in a0 and a1, the second word loaded without reading past the object. */
	expect_function("return in a0 and fa0", registers_ir, "r", float_int_expected);
	expect_function("return in a0 and a1", registers_ir, "s", ints_expected);
	expect_function("return in fa0 and fa1", registers_ir, "t", floats_expected);

	/* A call that returns {long; double} stores the two registers into the object it was given. */
	expect_function("call result parts", registers_ir, "c", call_expected);
}

/* Checks rv lower switch table: a table for close cases, with the index made from the zero-extended value and a range check before it. */
static void
test_rv_lower_switch_table(void)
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
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SLLI v1, v0, $32",
		"1: SRLI v1, v1, $32",
		"1: ADDI v1, v1, $-1",
		"1: LI v2, $4",
		"1: BCC LTU, v2, v1, b5",
		"1: J b6",
		"2: LI %a0, $10",
		"2: RET mask=1",
		"3: LI %a0, $20",
		"3: RET mask=1",
		"4: LI %a0, $30",
		"4: RET mask=1",
		"5: LI %a0, $0",
		"5: RET mask=1",
		"6: JMP_TABLE v1, %t4, $0",
		"6: JT_TARGET b2",
		"6: JT_TARGET b3",
		"6: JT_TARGET b4",
		"6: JT_TARGET b5",
		"6: JT_TARGET b2",
		NULL
	};
	static const char *const far_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [4096: b1, 4097: b1, 4098: b1, 4099: b2] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const far_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SLLI v1, v0, $32",
		"1: SRLI v1, v1, $32",
		"1: LI v2, $4096",
		"1: SUB v1, v1, v2",
		"1: LI v3, $3",
		"1: BCC LTU, v3, v1, b3",
		"1: J b4",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LI %a0, $2",
		"3: RET mask=1",
		"4: JMP_TABLE v1, %t4, $0",
		"4: JT_TARGET b2",
		"4: JT_TARGET b2",
		"4: JT_TARGET b2",
		"4: JT_TARGET b3",
		NULL
	};
	static const char *const wide_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  switch.i64 v1 [0x100000000: b1, 0x100000001: b1, 0x100000002: b1, 0x100000003: b2] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const wide_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: MV v1, v0",
		"1: LI v2, $4294967296",
		"1: SUB v1, v1, v2",
		"1: LI v3, $3",
		"1: BCC LTU, v3, v1, b3",
		"1: J b4",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LI %a0, $2",
		"3: RET mask=1",
		"4: JMP_TABLE v1, %t4, $0",
		"4: JT_TARGET b2",
		"4: JT_TARGET b2",
		"4: JT_TARGET b2",
		"4: JT_TARGET b3",
		NULL
	};
	static const char *const byte_ir[] = {
		"func $f global (i8 v1) -> i32 {",
		"b0:",
		"  switch.i8 v1 [1: b1, 2: b1, 3: b1, 4: b2] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const byte_expected[] = {
		"0: MV v0, %a0",
		"0: SLLI v0, v0, $56",
		"0: SRAI v0, v0, $56",
		"0: J b1",
		"1: ANDI v1, v0, $255",
		"1: ADDI v1, v1, $-1",
		"1: LI v2, $3",
		"1: BCC LTU, v2, v1, b3",
		"1: J b4",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LI %a0, $2",
		"3: RET mask=1",
		"4: JMP_TABLE v1, %t4, $0",
		"4: JT_TARGET b2",
		"4: JT_TARGET b2",
		"4: JT_TARGET b2",
		"4: JT_TARGET b3",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  switch.i32 -1 [5: b1, 0xffffffff: b2] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: J b1",
		"1: J b3",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LI %a0, $2",
		"3: RET mask=1",
		"4: LI %a0, $3",
		"4: RET mask=1",
		NULL
	};
	char switch_text[160];
	char function_text[4][200];
	const char *edge_ir[10];
	struct fixture fx;
	unsigned last;
	unsigned case_count;
	int has_table;

	/* The value is zero-extended to 64 bits and the first case is subtracted; an index above the last case goes to the default; the table is in a block of its own. */
	expect_function("table", ir, "f", expected);

	/* A first case that does not fit an immediate is subtracted from a register. */
	expect_function("far first case", far_ir, "f", far_expected);

	/* A byte is masked to its low byte. */
	expect_function("byte values", byte_ir, "f", byte_expected);

	/* A 64-bit value is not extended. */
	expect_function("64-bit values", wide_ir, "f", wide_expected);

	/* A constant switch jumps to the block that matches. */
	expect_function("constant", constant_ir, "f", constant_expected);

	/* Four cases are a table when they span at most three times their number of values, and a chain of compares beyond that. */
	for (case_count = 0;
	     case_count < 2;
	     case_count++) {
		last = 11 + case_count;
		sprintf(switch_text, "  switch.i32 v1 [0: b1, 1: b1, 2: b1, %u: b2] default b2", last);
		strcpy(function_text[0], "func $f global (i32 v1) -> i32 {");
		strcpy(function_text[1], "b0:");
		strcpy(function_text[2], "b1:");
		strcpy(function_text[3], "b2:");
		edge_ir[0] = function_text[0];
		edge_ir[1] = function_text[1];
		edge_ir[2] = switch_text;
		edge_ir[3] = function_text[2];
		edge_ir[4] = "  ret 1";
		edge_ir[5] = function_text[3];
		edge_ir[6] = "  ret 2";
		edge_ir[7] = "}";
		edge_ir[8] = NULL;

		fixture_parse(&fx, edge_ir);
		if (fx.parsed)
			fixture_lower(&fx, "f");

		if (fx.lowered) {
			has_table = find_instruction(&fx.func, RV_JMP_TABLE, 0) != NULL;
			CHECK_U64(has_table, case_count == 0);
		}

		fixture_close(&fx);
	}
}

/* Checks rv lower switch chain: one compare and branch per case, in blocks of their own, ending in a jump to the default. */
static void
test_rv_lower_switch_chain(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [0: b1, 5: b2, 100: b3] default b4",
		"b1:",
		"  ret 10",
		"b2:",
		"  ret 20",
		"b3:",
		"  ret 30",
		"b4:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: BCC EQ, v0, %zero, b2",
		"1: J b6",
		"2: LI %a0, $10",
		"2: RET mask=1",
		"3: LI %a0, $20",
		"3: RET mask=1",
		"4: LI %a0, $30",
		"4: RET mask=1",
		"5: LI %a0, $0",
		"5: RET mask=1",
		"6: LI v1, $5",
		"6: BCC EQ, v0, v1, b3",
		"6: J b7",
		"7: LI v2, $100",
		"7: BCC EQ, v0, v2, b4",
		"7: J b5",
		NULL
	};
	static const char *const empty_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [] default b1",
		"b1:",
		"  ret 7",
		"}",
		NULL
	};
	static const char *const empty_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: J b2",
		"2: LI %a0, $7",
		"2: RET mask=1",
		NULL
	};
	static const char *const negative_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [1: b1, 0xffffffff: b1] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const negative_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LI v1, $1",
		"1: BCC EQ, v0, v1, b2",
		"1: J b4",
		"2: LI %a0, $1",
		"2: RET mask=1",
		"3: LI %a0, $2",
		"3: RET mask=1",
		"4: LI v2, $-1",
		"4: BCC EQ, v0, v2, b2",
		"4: J b3",
		NULL
	};
	static const char *const dense_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [1: b1, 2: b1, 3: b2] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	struct fixture fx;

	/* A case value of zero is the zero register; the others are made in a register of the compare block. */
	expect_function("three cases", ir, "f", expected);

	/* Three cases are a chain however close they are: a table needs four. */
	fixture_parse(&fx, dense_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK(find_instruction(&fx.func, RV_JMP_TABLE, 0) == NULL);
		CHECK(find_instruction(&fx.func, RV_BCC, 2) != NULL);
	}

	fixture_close(&fx);

	/* No cases is a jump to the default. */
	expect_function("no cases", empty_ir, "f", empty_expected);

	/* A 32-bit case value is compared as the sign extension the register has. */
	expect_function("canonical case values", negative_ir, "f", negative_expected);
}

/* Checks rv lower memcpy inline and call: pieces by the alignment, a call for more than 128 bytes, and the fills. */
static void
test_rv_lower_memcpy_inline_and_call(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i32 v3) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 3 align 1",
		"  memcpy [v1], [v2] size 13 align 8",
		"  memcpy [v1], [v2] size 7 align 4",
		"  memcpy [v1], [v2] size 200 align 8",
		"  memset [v1], 1 size 13 align 8",
		"  memset [v1], v3 size 8 align 8",
		"  memset [v1], 0 size 256 align 8",
		"  memcpy [v1], [v2] size 8 align 4",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: J b1",
		"1: LB v3, [v1+0].1",
		"1: SB [v0+0].1, v3",
		"1: LB v3, [v1+1].1",
		"1: SB [v0+1].1, v3",
		"1: LB v3, [v1+2].1",
		"1: SB [v0+2].1, v3",
		"1: LD v4, [v1+0].8",
		"1: SD [v0+0].8, v4",
		"1: LW v4, [v1+8].4",
		"1: SW [v0+8].4, v4",
		"1: LB v4, [v1+12].1",
		"1: SB [v0+12].1, v4",
		"1: LW v5, [v1+0].4",
		"1: SW [v0+0].4, v5",
		"1: LH v5, [v1+4].2",
		"1: SH [v0+4].2, v5",
		"1: LB v5, [v1+6].1",
		"1: SB [v0+6].1, v5",
		"1: LI v6, $200",
		"1: MV %a0, v0",
		"1: MV %a1, v1",
		"1: MV %a2, v6",
		"1: CALL $memcpy call, {gp=3 fp=0 stack=0}",
		"1: LI v7, $72340172838076673",
		"1: SD [v0+0].8, v7",
		"1: SW [v0+8].4, v7",
		"1: SB [v0+12].1, v7",
		"1: ANDI v8, v2, $255",
		"1: LI v9, $72340172838076673",
		"1: MUL v8, v8, v9",
		"1: SD [v0+0].8, v8",
		"1: LI v10, $256",
		"1: MV %a0, v0",
		"1: MV %a1, %zero",
		"1: MV %a2, v10",
		"1: CALL $memset call, {gp=3 fp=0 stack=0}",
		"1: LW v11, [v1+0].4",
		"1: SW [v0+0].4, v11",
		"1: LW v11, [v1+4].4",
		"1: SW [v0+4].4, v11",
		"1: RET mask=0",
		NULL
	};
	static const char *const count_ir[] = {
		"func $f global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 128 align 8",
		"  memset [v1], 1 size 128 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const over_ir[] = {
		"func $f global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 129 align 8",
		"  memset [v1], 1 size 129 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const align_ir[] = {
		"func $f global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 6 align 2",
		"  ret",
		"}",
		"func $g global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 7 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const seven_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: LW v2, [v1+0].4",
		"1: SW [v0+0].4, v2",
		"1: LH v2, [v1+4].2",
		"1: SH [v0+4].2, v2",
		"1: LB v2, [v1+6].1",
		"1: SB [v0+6].1, v2",
		"1: RET mask=0",
		NULL
	};
	static const char *const align_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: LH v2, [v1+0].2",
		"1: SH [v0+0].2, v2",
		"1: LH v2, [v1+2].2",
		"1: SH [v0+2].2, v2",
		"1: LH v2, [v1+4].2",
		"1: SH [v0+4].2, v2",
		"1: RET mask=0",
		NULL
	};
	struct fixture fx;
	unsigned calls;
	unsigned loads;
	unsigned stores;

	/* A copy is a load and a store of the widest piece the alignment allows; a fill stores pieces of a pattern register; larger blocks call the library. */
	expect_function("copies and fills", ir, "f", expected);

	/* A copy of two-byte alignment is made of halfwords; one of seven bytes never reads past the object. */
	expect_function("two-byte alignment", align_ir, "f", align_expected);
	expect_function("seven bytes", align_ir, "g", seven_expected);

	/* 128 bytes are written out, 129 call the library. */
	fixture_parse(&fx, count_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		calls = 0;
		while (find_instruction(&fx.func, RV_CALL, calls) != NULL)
			calls++;

		loads = 0;
		while (find_instruction(&fx.func, RV_LD, loads) != NULL)
			loads++;

		stores = 0;
		while (find_instruction(&fx.func, RV_SD, stores) != NULL)
			stores++;

		CHECK_U64(calls, 0);
		CHECK_U64(loads, 16);
		CHECK_U64(stores, 32);
	}

	fixture_close(&fx);

	fixture_parse(&fx, over_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		calls = 0;
		while (find_instruction(&fx.func, RV_CALL, calls) != NULL)
			calls++;

		CHECK_U64(calls, 2);
	}

	fixture_close(&fx);
}

/* Checks rv lower alloca: the size rounded up to 16, subtracted from the stack pointer, and the frame pointer required. */
static void
test_rv_lower_alloca(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = alloca v1 align 16",
		"  v3 = alloca 40 align 8",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: ADDI v3, v0, $15",
		"1: ANDI v3, v3, $-16",
		"1: SUB_SP v3",
		"1: ALLOCA_ADDR v1",
		"1: LI v4, $40",
		"1: ADDI v5, v4, $15",
		"1: ANDI v5, v5, $-16",
		"1: SUB_SP v5",
		"1: ALLOCA_ADDR v2",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;

	expect_function("alloca", ir, "f", expected);

	/* The stack pointer moves, so the slots must be reached from the frame pointer. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered)
		CHECK_U64(fx.func.needs_frame_pointer, 1);

	fixture_close(&fx);
}

/* Appends the lines of the entry block of a variadic function that save a0 to a7 into the save area slot. */
static void
append_save_lines(
	struct zc_buf *out,
	unsigned slot)
{
	static const char *const names[8] = { "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7" };
	unsigned number;

	/* One doubleword each, eight bytes apart. */
	for (number = 0;
	     number < 8;
	     number++)
		zc_buf_printf(out, "0: SD [slot%u+%u].8, %%%s\n", slot, 8 * number, names[number]);
}

/* Lowers a variadic function and compares its machine code with the save lines and the expected lines. */
static void
expect_variadic(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	unsigned save_slot,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	fixture_parse(&fx, ir_lines);
	if (fx.parsed)
		fixture_lower(&fx, function);

	if (fx.lowered) {
		zc_buf_init(&actual);
		zc_buf_init(&expected);
		print_function(&actual, &fx.module, &fx.func);
		append_save_lines(&expected, save_slot);
		join_lines(&expected, expected_lines);
		zc_buf_putc(&expected, 0);
		compare_text(name, (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);
	}

	fixture_close(&fx);
}

/* Checks rv lower vastart vaarg: the save area is a slot of size 0 and alignment 64; va_start points past the named registers; va_arg reads where the list points and moves it on. */
static void
test_rv_lower_vastart_vaarg(void)
{
	static const char *const integer_ir[] = {
		"func $f global (i32 v1, ...) -> i32 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.i32 [v2]",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const integer_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SLOTADDR v1, [slot0+0].8",
		"1: SLOTADDR v3, [slot1+8].8",
		"1: SD [v1+0].8, v3",
		"1: LD v4, [v1+0].8",
		"1: LW v2, [v4+0].4",
		"1: ADDI v4, v4, $8",
		"1: SD [v1+0].8, v4",
		"1: MV %a0, v2",
		"1: RET mask=1",
		NULL
	};
	static const char *const mixed_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"agg A1 size 24 align 8",
		"func $g global (i64 v1, i64 v2, ...) -> f64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  vastart [v3]",
		"  v4 = vaarg.f64 [v3]",
		"  vaarg.blk A0 [v3], [v1]",
		"  vaarg.blk A1 [v3], [v2]",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const mixed_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: SLOTADDR v2, [slot0+0].8",
		"1: SLOTADDR v4, [slot1+16].8",
		"1: SD [v2+0].8, v4",
		"1: LD v5, [v2+0].8",
		"1: FLD v3, [v5+0].8",
		"1: ADDI v5, v5, $8",
		"1: SD [v2+0].8, v5",
		"1: LD v6, [v2+0].8",
		"1: LD v7, [v6+0].8",
		"1: SD [v0+0].8, v7",
		"1: LD v7, [v6+8].8",
		"1: SD [v0+8].8, v7",
		"1: ADDI v6, v6, $16",
		"1: SD [v2+0].8, v6",
		"1: LD v8, [v2+0].8",
		"1: LD v9, [v8+0].8",
		"1: ADDI v8, v8, $8",
		"1: LD v10, [v9+0].8",
		"1: SD [v1+0].8, v10",
		"1: LD v10, [v9+8].8",
		"1: SD [v1+8].8, v10",
		"1: LD v10, [v9+16].8",
		"1: SD [v1+16].8, v10",
		"1: SD [v2+0].8, v8",
		"1: FMV_D %fa0, v3",
		"1: RET mask=4",
		NULL
	};
	static const char *const long_double_ir[] = {
		"func $h global (...) -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  vastart [v1]",
		"  v2 = vaarg.f128 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const long_double_expected[] = {
		"0: J b1",
		"1: SLOTADDR v0, [slot0+0].8",
		"1: SLOTADDR v1, [slot2+0].8",
		"1: SD [v0+0].8, v1",
		"1: LD v2, [v0+0].8",
		"1: ADDI v2, v2, $15",
		"1: ANDI v2, v2, $-16",
		"1: LD v3, [v2+0].8",
		"1: SD [slot1+0].8, v3",
		"1: LD v3, [v2+8].8",
		"1: SD [slot1+8].8, v3",
		"1: ADDI v2, v2, $16",
		"1: SD [v0+0].8, v2",
		"1: RET mask=0",
		NULL
	};
	static const char *const aligned_ir[] = {
		"agg A0 size 16 align 16 leaves 0:i64 8:i64",
		"func $a global (i64 v1, ...) -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  vaarg.blk A0 [v2], [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const aligned_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SLOTADDR v1, [slot0+0].8",
		"1: SLOTADDR v2, [slot1+8].8",
		"1: SD [v1+0].8, v2",
		"1: LD v3, [v1+0].8",
		"1: ADDI v3, v3, $15",
		"1: ANDI v3, v3, $-16",
		"1: LD v4, [v3+0].8",
		"1: SD [v0+0].8, v4",
		"1: LD v4, [v3+8].8",
		"1: SD [v0+8].8, v4",
		"1: ADDI v3, v3, $16",
		"1: SD [v1+0].8, v3",
		"1: RET mask=0",
		NULL
	};
	static const char *const copy_ir[] = {
		"func $k global (i64 v1, i64 v2, ...) -> void {",
		"b0:",
		"  vacopy [v1], [v2]",
		"  vaend [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const copy_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: LD v2, [v1+0].8",
		"1: SD [v0+0].8, v2",
		"1: RET mask=0",
		NULL
	};
	static const char *const stack_ir[] = {
		"func $m global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, i64 v9, ...) -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v10 = slotaddr s0",
		"  vastart [v10]",
		"  ret",
		"}",
		NULL
	};
	static const char *const stack_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: MV v3, %a3",
		"0: MV v4, %a4",
		"0: MV v5, %a5",
		"0: MV v6, %a6",
		"0: MV v7, %a7",
		"0: LD v8, [%s0+0].8",
		"0: J b1",
		"1: SLOTADDR v9, [slot0+0].8",
		"1: ADDI v10, %s0, $8",
		"1: SD [v9+0].8, v10",
		"1: RET mask=0",
		NULL
	};
	struct fixture fx;
	const struct cg_slot *mark;

	/* The first unnamed argument is the second register of the save area; an int is read from where the list points and the list moves eight bytes. */
	expect_variadic("integer", integer_ir, "f", 1, integer_expected);

	/* A double is a floating load, a 16-byte aggregate is copied from the list, and one larger than 16 bytes is read through the pointer in the list. */
	expect_variadic("double and aggregates", mixed_ir, "g", 1, mixed_expected);

	/* A long double starts at an address that is a multiple of 16 and is copied into its slot. */
	expect_variadic("long double", long_double_ir, "h", 2, long_double_expected);

	/* An aggregate of 16-byte alignment starts at a multiple of 16 and is copied by doublewords. */
	expect_variadic("aligned aggregate", aligned_ir, "a", 1, aligned_expected);

	/* va_copy copies the pointer. */
	expect_variadic("copy and end", copy_ir, "k", 0, copy_expected);

	/* When the named arguments fill all eight registers, the first unnamed one is on the stack past them. */
	expect_variadic("named on the stack", stack_ir, "m", 1, stack_expected);

	/* The save area is marked by a slot of size zero and alignment 64, which the frame layout puts at s0 - 64. */
	fixture_parse(&fx, integer_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK_U64(cg_slot_count(&fx.func), 2);
		mark = cg_slot_at(&fx.func, 1);
		CHECK_U64(mark->size, 0);
		CHECK_U64(mark->align, 64);
	}

	fixture_close(&fx);
}

/* How many times the operand information test described each opcode. */
static unsigned char described_opcodes[RV_OP_LIMIT];

/* Builds an instruction of an opcode whose operands are virtual registers, and checks what the target says about it. */
static void
check_info(
	uint32_t opcode,
	unsigned flag0,
	unsigned flag1,
	unsigned flag2,
	unsigned flag3,
	int is_terminator,
	int is_call,
	int is_copy)
{
	struct cg_inst inst;
	struct cg_operand_info info;
	unsigned position;

	/* Four register operands; an instruction that reads an immediate in the position of the packed or mask operand gets one. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = opcode;
	inst.operand_count = 4;
	for (position = 0;
	     position < 4;
	     position++)
		inst.op[position] = cg_opd_reg(CG_VREG_BASE + position, 8);

	if (opcode == RV_CALL || opcode == RV_CALLR)
		inst.op[1] = cg_opd_imm(0, 8);

	if (opcode == RV_RET)
		inst.op[0] = cg_opd_imm(0, 8);

	ask_operand_info(&inst, &info);
	described_opcodes[opcode]++;
	CHECK_U64(info.flags[0], flag0);
	CHECK_U64(info.flags[1], flag1);
	CHECK_U64(info.flags[2], flag2);
	CHECK_U64(info.flags[3], flag3);
	CHECK_I64(info.is_terminator, is_terminator);
	CHECK_I64(info.is_call, is_call);
	CHECK_I64(info.is_copy, is_copy);
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++) {
		CHECK_I64(info.tied[position], -1);
		CHECK_U64(info.fixed[position], CG_REG_NONE);
	}
}

/* Checks the same description for every opcode of a list. */
static void
check_info_group(
	const uint32_t *opcodes,
	unsigned flag0,
	unsigned flag1,
	unsigned flag2,
	unsigned flag3,
	int is_terminator,
	int is_call,
	int is_copy)
{
	unsigned number;

	/* The list ends with 0. */
	for (number = 0;
	     opcodes[number] != 0;
	     number++)
		check_info(opcodes[number], flag0, flag1, flag2, flag3, is_terminator, is_call, is_copy);
}

/* Checks the description of an inline assembly statement: no operand is read or written, the three lists of its description are the implicit uses, definitions and clobbers. */
static void
check_asm_info(void)
{
	static struct cg_asm description;
	struct cg_inst inst;
	struct cg_operand_info info;
	unsigned position;

	memset(&description, 0, sizeof(description));
	description.uses[0] = RV_X10;
	description.uses[1] = RV_F10;
	description.defs[0] = RV_X5;
	description.clobbers[0] = RV_X6;
	description.clobbers[1] = RV_X9;
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_ASM;
	inst.inline_asm = &description;

	ask_operand_info(&inst, &info);
	described_opcodes[RV_ASM]++;
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++) {
		CHECK_U64(info.flags[position], 0);
		CHECK_I64(info.tied[position], -1);
		CHECK_U64(info.fixed[position], CG_REG_NONE);
	}

	CHECK_I64(info.is_terminator, 0);
	CHECK_I64(info.is_call, 0);
	CHECK_I64(info.is_copy, 0);
	CHECK(info.implicit_uses == description.uses);
	CHECK(info.implicit_defs == description.defs);
	CHECK(info.clobbers == description.clobbers);
}

/* Checks the description of the sub-word atomic with three or four operands: the three registers are fixed to t0, t1 and t2 and are read and written, the first only written by the read-modify-write. */
static void
check_subword_info(
	unsigned operand_count)
{
	struct cg_inst inst;
	struct cg_operand_info info;
	unsigned position;

	/* Three registers, and for the read-modify-write the immediate of the ordering and the operation. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_ATOMIC_SUBWORD;
	inst.operand_count = operand_count;
	inst.op[0] = cg_opd_reg(RV_X5, 1);
	inst.op[1] = cg_opd_reg(RV_X6, 8);
	inst.op[2] = cg_opd_reg(RV_X7, 8);
	if (operand_count == 4)
		inst.op[3] = cg_opd_imm(0, 8);

	ask_operand_info(&inst, &info);

	/* The first register is read as the expected value of an exchange; the others are read and written. */
	if (operand_count == 4)
		CHECK_U64(info.flags[0], CG_DEF);
	else
		CHECK_U64(info.flags[0], CG_USE | CG_DEF);

	CHECK_U64(info.flags[1], CG_USE | CG_DEF);
	CHECK_U64(info.flags[2], CG_USE | CG_DEF);
	CHECK_U64(info.flags[3], 0);
	CHECK_U64(info.fixed[0], RV_X5);
	CHECK_U64(info.fixed[1], RV_X6);
	CHECK_U64(info.fixed[2], RV_X7);
	CHECK_U64(info.fixed[3], CG_REG_NONE);
	CHECK_I64(info.is_terminator, 0);
	CHECK_I64(info.is_call, 0);
	CHECK_I64(info.is_copy, 0);
	CHECK(info.clobbers == NULL);
	CHECK(info.implicit_uses == NULL);
	CHECK(info.implicit_defs == NULL);
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		CHECK_I64(info.tied[position], -1);
}

/* Checks rv operand info every opcode: the flags of every operand, terminator, call and copy, and the implicit lists of calls and returns. */
static void
test_rv_operand_info_every_opcode(void)
{
	static const uint32_t defines_only[] = {
		RV_LI, RV_LUI, RV_LA, RV_SLOTADDR, RV_ALLOCA_ADDR, RV_SP_SAVE, RV_TLS_LE, RV_TLS_IE, 0
	};
	static const uint32_t copies[] = { RV_MV, RV_FMV_S, RV_FMV_D, 0 };
	static const uint32_t one_source[] = {
		RV_ADDI, RV_ADDIW, RV_ANDI, RV_ORI, RV_XORI, RV_SLTI, RV_SLTIU,
		RV_SLLI, RV_SLLIW, RV_SRLI, RV_SRLIW, RV_SRAI, RV_SRAIW,
		RV_FNEG_S, RV_FNEG_D, RV_FCVT_S_D, RV_FCVT_D_S,
		RV_FCVT_W_S, RV_FCVT_WU_S, RV_FCVT_L_S, RV_FCVT_LU_S,
		RV_FCVT_W_D, RV_FCVT_WU_D, RV_FCVT_L_D, RV_FCVT_LU_D,
		RV_FCVT_S_W, RV_FCVT_S_WU, RV_FCVT_S_L, RV_FCVT_S_LU,
		RV_FCVT_D_W, RV_FCVT_D_WU, RV_FCVT_D_L, RV_FCVT_D_LU,
		RV_FMV_X_W, RV_FMV_X_D, RV_FMV_W_X, RV_FMV_D_X, RV_LR, 0
	};
	static const uint32_t two_sources[] = {
		RV_ADD, RV_ADDW, RV_SUB, RV_SUBW, RV_AND, RV_OR, RV_XOR,
		RV_SLL, RV_SLLW, RV_SRL, RV_SRLW, RV_SRA, RV_SRAW, RV_SLT, RV_SLTU,
		RV_MUL, RV_MULW, RV_MULHU, RV_MULH, RV_DIV, RV_DIVU, RV_DIVW, RV_DIVUW, RV_REM, RV_REMU, RV_REMW, RV_REMUW,
		RV_FADD_S, RV_FADD_D, RV_FSUB_S, RV_FSUB_D, RV_FMUL_S, RV_FMUL_D, RV_FDIV_S, RV_FDIV_D,
		RV_FEQ_S, RV_FEQ_D, RV_FLT_S, RV_FLT_D, RV_FLE_S, RV_FLE_D, RV_SC, RV_AMO, 0
	};
	static const uint32_t loads[] = {
		RV_LB, RV_LH, RV_LW, RV_LD, RV_LBU, RV_LHU, RV_LWU, RV_FLW, RV_FLD, 0
	};
	static const uint32_t stores[] = {
		RV_SB, RV_SH, RV_SW, RV_SD, RV_FSW, RV_FSD, 0
	};
	static const uint32_t jumps[] = { RV_J, RV_JT_TARGET, 0 };
	static const uint32_t uses_first[] = { RV_SUB_SP, RV_SP_RESTORE, 0 };
	static const cg_reg expected_clobbers[36] = {
		RV_X1, RV_X5, RV_X6, RV_X7,
		RV_X10, RV_X11, RV_X12, RV_X13, RV_X14, RV_X15, RV_X16, RV_X17,
		RV_X28, RV_X29, RV_X30, RV_X31,
		RV_F0, RV_F1, RV_F2, RV_F3, RV_F4, RV_F5, RV_F6, RV_F7,
		RV_F10, RV_F11, RV_F12, RV_F13, RV_F14, RV_F15, RV_F16, RV_F17,
		RV_F28, RV_F29, RV_F30, RV_F31
	};
	struct cg_inst inst;
	struct cg_operand_info info;
	unsigned number;

	/* No lowering has filled the call tables yet, so the question itself must fill them. */
	check_info_group(defines_only, CG_DEF, 0, 0, 0, 0, 0, 0);
	check_info_group(copies, CG_DEF, CG_USE, 0, 0, 0, 0, 1);
	check_info_group(one_source, CG_DEF, CG_USE, 0, 0, 0, 0, 0);
	check_info_group(two_sources, CG_DEF, CG_USE, CG_USE, 0, 0, 0, 0);
	check_info_group(loads, CG_DEF, 0, 0, 0, 0, 0, 0);
	check_info_group(stores, 0, CG_USE, 0, 0, 0, 0, 0);
	check_info_group(jumps, 0, 0, 0, 0, 1, 0, 0);
	check_info_group(uses_first, CG_USE, 0, 0, 0, 0, 0, 0);
	check_info(RV_BCC, 0, CG_USE, CG_USE, 0, 1, 0, 0);
	check_info(RV_JMP_TABLE, CG_USE, 0, 0, 0, 1, 0, 0);
	check_info(RV_RET, 0, 0, 0, 0, 1, 0, 0);
	check_info(RV_CALL, 0, 0, 0, 0, 0, 1, 0);
	check_info(RV_CALLR, CG_USE, 0, 0, 0, 0, 1, 0);
	check_info(RV_FENCE, 0, 0, 0, 0, 0, 0, 0);
	check_info(RV_TRAP, 0, 0, 0, 0, 0, 0, 0);
	check_info(RV_CAS, CG_EARLY_DEF, CG_USE, CG_USE, CG_USE, 0, 0, 0);
	check_info(RV_TLS_GD, 0, 0, 0, 0, 0, 1, 0);

	/* An inline assembly statement names no operand and reads, writes and destroys the registers of its description. */
	check_asm_info();

	/* The sub-word atomic has two forms: the read-modify-write of four operands and the compare and exchange of three. */
	check_subword_info(4);
	check_subword_info(3);
	described_opcodes[RV_ATOMIC_SUBWORD]++;

	/* Every opcode was described exactly once. */
	for (number = 1;
	     number < RV_OP_LIMIT;
	     number++) {
		if (described_opcodes[number] != 1)
			printf("  opcode %s described %u times\n", opcode_names[number], (unsigned)described_opcodes[number]);

		CHECK_U64(described_opcodes[number], 1);
	}

	/* A call reads the argument registers its packed operand counts: three integer and two floating ones. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_CALL;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_sym(3, 0, CG_REF_CALL);
	inst.op[1] = cg_opd_imm(3 | (2 << 4) | (32 << 8), 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 5);
	CHECK_U64(info.implicit_uses[0], RV_X10);
	CHECK_U64(info.implicit_uses[1], RV_X11);
	CHECK_U64(info.implicit_uses[2], RV_X12);
	CHECK_U64(info.implicit_uses[3], RV_F10);
	CHECK_U64(info.implicit_uses[4], RV_F11);

	/* A call destroys the caller-saved registers and nothing else, and may write a0, a1, fa0 and fa1. */
	CHECK_U64(list_length(info.clobbers), 36);
	for (number = 0;
	     number < 36;
	     number++)
		CHECK_U64(list_has(info.clobbers, expected_clobbers[number]), 1);

	CHECK_U64(list_has(info.clobbers, RV_X8), 0);
	CHECK_U64(list_has(info.clobbers, RV_X9), 0);
	CHECK_U64(list_has(info.clobbers, RV_SP), 0);
	CHECK_U64(list_has(info.clobbers, RV_F8), 0);
	CHECK_U64(list_length(info.implicit_defs), 4);
	CHECK_U64(list_has(info.implicit_defs, RV_X10), 1);
	CHECK_U64(list_has(info.implicit_defs, RV_X11), 1);
	CHECK_U64(list_has(info.implicit_defs, RV_F10), 1);
	CHECK_U64(list_has(info.implicit_defs, RV_F11), 1);

	/* The general-dynamic thread-local sequence is a call: the same caller-saved registers are destroyed, it reads nothing and writes the result registers. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_TLS_GD;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_sym(3, 0, CG_REF_TLS_GD);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 0);
	CHECK_U64(list_length(info.clobbers), 36);
	for (number = 0;
	     number < 36;
	     number++)
		CHECK_U64(list_has(info.clobbers, expected_clobbers[number]), 1);

	CHECK_U64(list_length(info.implicit_defs), 4);
	CHECK_U64(list_has(info.implicit_defs, RV_X10), 1);
	CHECK_U64(list_has(info.implicit_defs, RV_X11), 1);
	CHECK_U64(list_has(info.implicit_defs, RV_F10), 1);
	CHECK_U64(list_has(info.implicit_defs, RV_F11), 1);

	/* A call with integer registers only, or with floating registers only, reads just those. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_CALL;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_sym(3, 0, CG_REF_CALL);
	inst.op[1] = cg_opd_imm(3, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 3);
	CHECK_U64(info.implicit_uses[2], RV_X12);
	inst.op[1] = cg_opd_imm(3 << 4, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 3);
	CHECK_U64(info.implicit_uses[0], RV_F10);
	CHECK_U64(info.implicit_uses[2], RV_F12);

	/* A call with no register argument reads nothing, one with eight of each reads sixteen. */
	inst.op[1] = cg_opd_imm(0, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 0);
	inst.op[1] = cg_opd_imm(8 | (8 << 4), 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 16);
	CHECK_U64(info.implicit_uses[7], RV_X17);
	CHECK_U64(info.implicit_uses[8], RV_F10);
	CHECK_U64(info.implicit_uses[15], RV_F17);

	/* A return reads the registers its mask names, in the order a0, a1, fa0, fa1. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_RET;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_imm(5, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 2);
	CHECK_U64(info.implicit_uses[0], RV_X10);
	CHECK_U64(info.implicit_uses[1], RV_F10);

	inst.op[0] = cg_opd_imm(15, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 4);
	CHECK_U64(info.implicit_uses[1], RV_X11);
	CHECK_U64(info.implicit_uses[3], RV_F11);

	inst.op[0] = cg_opd_imm(0, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 0);

	/* The zero register is a constant: a read of it is no use, and the other operands keep theirs. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_SUB;
	inst.operand_count = 3;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 8);
	inst.op[1] = cg_opd_reg(RV_ZERO, 8);
	inst.op[2] = cg_opd_reg(CG_VREG_BASE + 1, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], CG_DEF);
	CHECK_U64(info.flags[1], 0);
	CHECK_U64(info.flags[2], CG_USE);

	/* A write to the zero register is no definition either. */
	inst.op[0] = cg_opd_reg(RV_ZERO, 8);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE, 8);
	inst.op[2] = cg_opd_reg(CG_VREG_BASE + 1, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], 0);
	CHECK_U64(info.flags[1], CG_USE);

	/* A move is a copy only when both of its operands are registers. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_MV;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 8);
	inst.op[1] = cg_opd_imm(5, 8);
	ask_operand_info(&inst, &info);
	CHECK_I64(info.is_copy, 0);
	inst.op[0] = cg_opd_imm(5, 8);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE, 8);
	ask_operand_info(&inst, &info);
	CHECK_I64(info.is_copy, 0);

	/* A move of a register to a register is a copy; a move from the zero register is one too, and a floating move between registers is. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_MV;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 8);
	inst.op[1] = cg_opd_reg(RV_X10, 8);
	ask_operand_info(&inst, &info);
	CHECK_I64(info.is_copy, 1);
	CHECK_U64(info.flags[1], CG_USE);
}

/* Lowers a function that has a form riscv64 cannot do and checks that it is refused with one diagnostic. */
static void
expect_refused(
	const char *name,
	const char *const *ir_lines)
{
	struct fixture fx;
	int status;

	fixture_parse(&fx, ir_lines);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		cg_func_init(&fx.func, &fx.arena, "f");
		fx.lowered = 1;
		status = rv_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		if (status != -1)
			printf("  in case %s\n", name);

		CHECK_I64(status, -1);
		CHECK_U64(fx.diag.error_count, 1);
	}

	fixture_close(&fx);
}

/* Checks rv lower errors: va_start in a function that is not variadic, a rotation (which stays two shifts on this target), an alloca aligned more than the stack, and a register variable in a spill scratch register. */
static void
test_rv_lower_errors(void)
{
	static const char *const vastart_ir[] = {
		"func $f global (i32 v1) -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char *const alloca_ir[] = {
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  v2 = alloca v1 align 32",
		"  ret",
		"}",
		NULL
	};
	static const char *const scratch_ir[] = {
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  asm \"T\" (in r@t5.i64 v1) !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const rotate_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = rotl.i32 v1, 7",
		"  ret v2",
		"}",
		NULL
	};

	expect_refused("vastart", vastart_ir);
	expect_refused("rotation", rotate_ir);
	expect_refused("alloca", alloca_ir);
	expect_refused("register variable in a spill scratch register", scratch_ir);
}

/* Checks rv successors: each terminator names the blocks it can reach, and the flow graph of a lowered function is right. */
static void
test_rv_successors(void)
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
		"  ret 0",
		"}",
		NULL
	};
	struct zc_vec succs;
	struct cg_inst inst;
	struct fixture fx;
	const struct cg_block *block;
	const uint32_t *item;

	zc_vec_init(&succs, sizeof(uint32_t));

	/* A conditional branch names its target; the jump after it names the other. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_BCC;
	inst.operand_count = 4;
	inst.op[0] = cg_opd_imm(RV_CC_NE, 8);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE, 8);
	inst.op[2] = cg_opd_reg(RV_ZERO, 8);
	inst.op[3] = cg_opd_block(7);
	rv_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 7);

	zc_vec_truncate(&succs, 0);
	inst.opcode = RV_J;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_block(9);
	rv_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 9);

	zc_vec_truncate(&succs, 0);
	inst.opcode = RV_JT_TARGET;
	inst.op[0] = cg_opd_block(4);
	rv_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 4);

	/* A return and the jump that reads the table index name nothing: the entries after it do. */
	zc_vec_truncate(&succs, 0);
	inst.opcode = RV_RET;
	inst.op[0] = cg_opd_imm(0, 8);
	rv_successors(&inst, &succs);
	CHECK_U64(succs.count, 0);

	inst.opcode = RV_JMP_TABLE;
	rv_successors(&inst, &succs);
	CHECK_U64(succs.count, 0);
	zc_vec_free(&succs);

	/* The flow graph of a switch: the range check reaches the default and the table block; the table block reaches each case once. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		block = cg_block_at(&fx.func, 0);
		CHECK_U64(block->succs.count, 1);
		item = zc_vec_at(&block->succs, 0);
		CHECK_U64(*item, 1);

		block = cg_block_at(&fx.func, 1);
		CHECK_U64(block->succs.count, 2);
		item = zc_vec_at(&block->succs, 0);
		CHECK_U64(*item, 5);
		item = zc_vec_at(&block->succs, 1);
		CHECK_U64(*item, 6);

		block = cg_block_at(&fx.func, 6);
		CHECK_U64(block->succs.count, 4);
		item = zc_vec_at(&block->succs, 0);
		CHECK_U64(*item, 2);
		item = zc_vec_at(&block->succs, 1);
		CHECK_U64(*item, 3);
		item = zc_vec_at(&block->succs, 2);
		CHECK_U64(*item, 4);
		item = zc_vec_at(&block->succs, 3);
		CHECK_U64(*item, 5);

		block = cg_block_at(&fx.func, 2);
		CHECK_U64(block->succs.count, 0);
	}

	fixture_close(&fx);
}

/* Runs the steps of a constant like the machine would, from a zero register: the value they build. */
static int64_t
run_constant_steps(
	const struct rv_const_step *steps,
	unsigned count)
{
	uint64_t value;
	uint64_t sum;
	uint32_t low;
	unsigned number;

	/* Each step reads the register the one before it wrote. */
	value = 0;
	for (number = 0;
	     number < count;
	     number++) {
		if (steps[number].op == RV_LUI) {
			low = (uint32_t)((uint64_t)steps[number].imm & 0xFFFFFU) << 12;
			value = (uint64_t)low;
			if ((low & 0x80000000UL) != 0)
				value |= 0xFFFFFFFF00000000UL;
		} else if (steps[number].op == RV_ADDIW) {
			sum = value + (uint64_t)steps[number].imm;
			low = (uint32_t)(sum & 0xFFFFFFFFUL);
			value = (uint64_t)low;
			if ((low & 0x80000000UL) != 0)
				value |= 0xFFFFFFFF00000000UL;
		} else if (steps[number].op == RV_ADDI) {
			value = value + (uint64_t)steps[number].imm;
		} else if (steps[number].op == RV_SLLI) {
			value = value << (unsigned)steps[number].imm;
		} else {
			CHECK(0);
		}
	}

	return (int64_t)value;
}

/* Checks one value: its steps are at most 8, start from the zero register and build the value. */
static void
check_constant_steps(
	int64_t value)
{
	struct rv_const_step steps[8];
	unsigned count;
	int64_t built;

	count = rv_constant_steps(value, steps);
	CHECK(count >= 1);
	CHECK(count <= 8);
	if (count < 1 || count > 8)
		return;

	CHECK(steps[0].op == RV_LUI || steps[0].op == RV_ADDI);
	built = run_constant_steps(steps, count);
	if (built != value)
		printf("  constant %ld built as %ld\n", (long)value, (long)built);

	CHECK_I64(built, value);
}

/* Checks rv constant steps: the examples worked out by hand from the instruction semantics, then random values run on a small model of the instructions. */
static void
test_rv_constant_steps(void)
{
	struct rv_const_step steps[8];
	uint64_t state;
	uint64_t random;
	unsigned count;
	unsigned shift;
	unsigned number;

	/* 0 and 2047 are one addi from the zero register. */
	count = rv_constant_steps(0, steps);
	CHECK_U64(count, 1);
	CHECK_U64(steps[0].op, RV_ADDI);
	CHECK_I64(steps[0].imm, 0);

	count = rv_constant_steps(2047, steps);
	CHECK_U64(count, 1);
	CHECK_U64(steps[0].op, RV_ADDI);
	CHECK_I64(steps[0].imm, 2047);

	count = rv_constant_steps(-2048, steps);
	CHECK_U64(count, 1);
	CHECK_U64(steps[0].op, RV_ADDI);
	CHECK_I64(steps[0].imm, -2048);

	/* 2048: hi = (2048 + 2048) >> 12 = 1, lo = 2048 - 4096 = -2048. */
	count = rv_constant_steps(2048, steps);
	CHECK_U64(count, 2);
	CHECK_U64(steps[0].op, RV_LUI);
	CHECK_I64(steps[0].imm, 1);
	CHECK_U64(steps[1].op, RV_ADDIW);
	CHECK_I64(steps[1].imm, -2048);

	/* 0x7FFFFFFF: the lui of 0x80000 is negative, and addiw of -1 on it gives the positive value. */
	count = rv_constant_steps(0x7FFFFFFF, steps);
	CHECK_U64(count, 2);
	CHECK_U64(steps[0].op, RV_LUI);
	CHECK_I64(steps[0].imm, 0x80000);
	CHECK_U64(steps[1].op, RV_ADDIW);
	CHECK_I64(steps[1].imm, -1);

	/* -2049: hi = (-2049 + 2048) >> 12 = -1, the field 0xFFFFF; lo = -2049 + 4096 = 2047. */
	count = rv_constant_steps(-2049, steps);
	CHECK_U64(count, 2);
	CHECK_U64(steps[0].op, RV_LUI);
	CHECK_I64(steps[0].imm, 0xFFFFF);
	CHECK_U64(steps[1].op, RV_ADDIW);
	CHECK_I64(steps[1].imm, 2047);

	/* 0x100000000 is 1 shifted left by 32. */
	count = rv_constant_steps(0x100000000L, steps);
	CHECK_U64(count, 2);
	CHECK_U64(steps[0].op, RV_ADDI);
	CHECK_I64(steps[0].imm, 1);
	CHECK_U64(steps[1].op, RV_SLLI);
	CHECK_I64(steps[1].imm, 32);

	/* The ends of the 64-bit range and the edges of the 32-bit and 12-bit ranges are built correctly. */
	check_constant_steps(-2147483647L - 1);
	check_constant_steps(2147483647L);
	check_constant_steps(2147483648UL);
	check_constant_steps(-2147483649L);
	check_constant_steps((int64_t)0x7FFFFFFFFFFFFFFFUL);
	check_constant_steps((int64_t)0x8000000000000000UL);
	check_constant_steps((int64_t)0xFFFFFFFFFFFFFFFFUL);
	check_constant_steps(0x0123456789ABCDEFL);
	check_constant_steps(72340172838076673L);
	check_constant_steps(-72340172838076673L);

	/* 100000 pseudo-random values of every width and with trailing zeros are built correctly. */
	state = 88172645463325252UL;
	for (number = 0;
	     number < 100000;
	     number++) {
		state ^= state << 13;
		state ^= state >> 7;
		state ^= state << 17;
		random = state;
		shift = (unsigned)(number % 64);
		if ((number & 1U) != 0)
			random = random >> shift;
		else if ((number & 2U) != 0)
			random = random << shift;

		if ((number & 4U) != 0)
			random = (uint64_t)0 - random;

		check_constant_steps((int64_t)random);
	}
}

/* Checks rv lower floating operations: every floating operation of IR is handed on and comes back as the one instruction of its own (the details are the tests of test_rv_fp). */
static void
test_rv_lower_floating_operations(void)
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
		"0: FMV_D v0, %fa0",
		"0: FMV_S v1, %fa1",
		"0: MV v2, %a0",
		"0: J b1",
		"1: FADD_D v3, v0, v0",
		"1: FSUB_D v4, v3, v0",
		"1: FMUL_D v5, v4, v3",
		"1: FDIV_D v6, v5, v4",
		"1: FNEG_D v7, v6",
		"1: FLT_D v8, v7, v0",
		"1: FCVT_D_W v9, v2",
		"1: FCVT_D_WU v10, v2",
		"1: FCVT_W_D v11, v9",
		"1: FCVT_WU_D v12, v10",
		"1: FCVT_D_S v13, v1",
		"1: FCVT_S_D v14, v13",
		"1: FMV_D %fa0, v7",
		"1: RET mask=4",
		NULL
	};

	/* The double and the float come in fa0 and fa1 and the integer in a0; a less-than is flt; the result is returned in fa0. */
	expect_function("floating", ir, "f", expected);
}

/* Checks rv lower c17 operations: the stack save and restore, the atomic operations and the fence each lower to the machine form the C99 and C17 back end defines (the details are the tests of test_rv_c17). */
static void
test_rv_lower_c17_operations(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = stacksave",
		"  v4 = atomic.load.i64 [v1] seq_cst",
		"  atomic.store.i64 [v1], v2 release",
		"  v5 = atomic.rmw.add.i64 [v1], v2 acq_rel",
		"  v6 = cmpxchg.i64 [v1], [v2], v4 seq_cst seq_cst",
		"  fence seq_cst",
		"  stackrestore v3",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: SP_SAVE v2",
		"1: FENCE $51",
		"1: LD v3, [v0+0].8",
		"1: FENCE $35",
		"1: FENCE $49",
		"1: SD [v0+0].8, v1",
		"1: AMO v4, v0, v1, $7",
		"1: LD %t1, [v1+0].8",
		"1: MV %t2, v3",
		"1: CAS v6, v0, %t1, %t2",
		"1: SUB v7, v6, %t1",
		"1: SLTIU v5, v7, $1",
		"1: BCC NE, v5, %zero, b3",
		"1: J b2",
		"2: SD [v1+0].8, v6",
		"2: J b3",
		"3: FENCE $51",
		"3: SP_RESTORE v2",
		"3: MV %a0, v4",
		"3: RET mask=1",
		NULL
	};

	/* A seq_cst load is fenced on both sides, a release store before, an acq_rel AMO carries both ordering bits, and the exchange makes the loop and a block that writes the old value back. */
	expect_function("c17 operations", ir, "f", expected);
}

/* Checks the frame address: the frame pointer register s0 is copied into the result. */
static void
test_rv_lower_frameaddr(void)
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
		"0: J b1",
		"1: MV v0, %s0",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};

	expect_function("frame address", ir, "f", expected);
}

/* Checks the return address: ra is loaded from just below s0, and from under the save area in a variadic function. */
static void
test_rv_lower_retaddr(void)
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
		"0: J b1",
		"1: LD v0, [%s0-8].8",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};
	static const char *const variadic_ir[] = {
		"func $g global (...) -> i64 {",
		"b0:",
		"  v1 = retaddr",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const variadic_expected[] = {
		"0: J b1",
		"1: LD v0, [%s0-72].8",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};

	expect_function("return address", ir, "f", expected);
	expect_variadic("variadic return address", variadic_ir, "g", 0, variadic_expected);
}

/* Checks unsigned and signed 64-bit high-multiply lowering to MULHU and MULH. */
static void
test_rv_lower_mulh(void)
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
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: MULHU v2, v0, v1",
		"1: MULH v3, v2, v1",
		"1: MV %a0, v3",
		"1: RET mask=1",
		NULL
	};

	/* Verifies the exact lowered MULHU/MULH instructions and operands. */
	expect_function("high multiply", ir, "h", expected);
}

static void check_register_list(const char *name, const cg_reg *actual, const cg_reg *expected, unsigned count);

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

/* Checks that an operand of a register variable is put in the register its variable names, and that a callee-saved one is recorded for the prologue. */
static void
test_rv_lower_asm_register_variable(void)
{
	static const char *const fixed_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"T\" (out r@a1.i64 [v2], in r@a7.i64 v1) !volatile",
		"  v3 = load.i64 [v2+0] align 8",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const fixed_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SLOTADDR v1, [slot0+0].8",
		"1: MV %a7, v0",
		"1: ASM",
		"1: SD [v1+0].8, %a1",
		"1: LD v2, [v1+0].8",
		"1: MV %a0, v2",
		"1: RET mask=1",
		NULL
	};
	static const char *const saved_ir[] = {
		"func $g global () -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  asm \"T\" (out r@s1.i64 [v1]) !volatile",
		"  v2 = load.i64 [v1+0] align 8",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const saved_expected[] = {
		"0: J b1",
		"1: SLOTADDR v0, [slot0+0].8",
		"1: ASM",
		"1: SD [v0+0].8, %s1",
		"1: LD v1, [v0+0].8",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};
	static const cg_reg fixed_uses[] = { RV_X17 };
	static const cg_reg fixed_defs[] = { RV_X11 };
	static const cg_reg saved_defs[] = { RV_X9 };
	struct fixture fx;
	const struct cg_inst *inst;

	/* The output is in a1 and the input in a7, as the variables name them. */
	fixture_parse(&fx, fixed_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	compare_lowered("asm register variables", &fx, fixed_expected);
	inst = NULL;
	if (fx.lowered)
		inst = find_instruction(&fx.func, RV_ASM, 0);

	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->inline_asm->operand_count, 2);
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, RV_X11, 8, 0);
		check_asm_operand(inst->inline_asm, 1, CG_ASM_REG, RV_X17, 8, 0);
		check_asm_lists(inst->inline_asm, fixed_uses, 1, fixed_defs, 1, NULL, 0);
		CHECK_U64(fx.func.used_callee_saved, 0);
	}

	fixture_close(&fx);

	/* An output in a callee-saved register is saved by the prologue. */
	fixture_parse(&fx, saved_ir);
	if (fx.parsed)
		fixture_lower(&fx, "g");

	compare_lowered("asm register variable saved", &fx, saved_expected);
	inst = NULL;
	if (fx.lowered)
		inst = find_instruction(&fx.func, RV_ASM, 0);

	CHECK(inst != NULL);
	if (inst != NULL) {
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, RV_X9, 8, 0);
		check_asm_lists(inst->inline_asm, NULL, 0, saved_defs, 1, NULL, 0);
		CHECK_U64(fx.func.used_callee_saved, (uint64_t)1 << RV_X9);
	}

	fixture_close(&fx);
}

/* Checks the lowering of inline assembly: where the operands are put, the lists of the description and the callee-saved registers it records. */
static void
test_rv_lower_asm(void)
{
	static const char *const time_ir[] = {
		"func $f global () -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  asm \"rdtime %0\" (out r.i64 [v1]) !volatile",
		"  v2 = load.i64 [v1+0] align 8",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const time_expected[] = {
		"0: J b1",
		"1: SLOTADDR v0, [slot0+0].8",
		"1: ASM",
		"1: SD [v0+0].8, %t0",
		"1: LD v1, [v0+0].8",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};
	static const char *const mixed_ir[] = {
		"func $g global (i64 v1, i64 v2) -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  asm \"T\" (out& r.i64 [v3], in r.i64 v1, in m.void [v2]) clobber(\"t0\", \"t1\")",
		"  v4 = load.i64 [v3+0] align 8",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const mixed_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: SLOTADDR v2, [slot0+0].8",
		"1: MV %t3, v0",
		"1: MV %a0, v1",
		"1: ASM",
		"1: SD [v2+0].8, %t2",
		"1: LD v3, [v2+0].8",
		"1: MV %a0, v3",
		"1: RET mask=1",
		NULL
	};
	static const char *const match_ir[] = {
		"func $h global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"addiw %0, %1, %2\" (out r.i32 [v2], in 0.i32 v1, in i.i32 40) clobber(\"s1\", \"fs0\")",
		"  v3 = load.i32 [v2+0] align 4",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const match_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SLOTADDR v1, [slot0+0].8",
		"1: MV %t0, v0",
		"1: ASM",
		"1: SW [v1+0].4, %t0",
		"1: LW v2, [v1+0].4",
		"1: MV %a0, v2",
		"1: RET mask=1",
		NULL
	};
	static const char *const float_ir[] = {
		"func $d global (f64 v1, f64 v2) -> f64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  asm \"fadd.d %0, %1, %2\" (out f.f64 [v3], in f.f64 v1, in f.f64 v2) !volatile",
		"  v4 = load.f64 [v3+0] align 8",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const float_expected[] = {
		"0: FMV_D v0, %fa0",
		"0: FMV_D v1, %fa1",
		"0: J b1",
		"1: SLOTADDR v2, [slot0+0].8",
		"1: FMV_D %ft1, v0",
		"1: FMV_D %ft2, v1",
		"1: ASM",
		"1: FSD [v2+0].8, %ft0",
		"1: FLD v3, [v2+0].8",
		"1: FMV_D %fa0, v3",
		"1: RET mask=4",
		NULL
	};
	static const char *const float_match_ir[] = {
		"func $m global (f64 v1) -> f64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"fsqrt.d %0, %0\" (out f.f64 [v2], in 0.f64 v1) !volatile",
		"  v3 = load.f64 [v2+0] align 8",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const float_match_expected[] = {
		"0: FMV_D v0, %fa0",
		"0: J b1",
		"1: SLOTADDR v1, [slot0+0].8",
		"1: FMV_D %ft0, v0",
		"1: ASM",
		"1: FSD [v1+0].8, %ft0",
		"1: FLD v2, [v1+0].8",
		"1: FMV_D %fa0, v2",
		"1: RET mask=4",
		NULL
	};
	static const cg_reg float_match_uses[] = { RV_F0 };
	static const cg_reg float_match_defs[] = { RV_F0 };
	static const cg_reg time_defs[] = { RV_X5 };
	static const cg_reg mixed_uses[] = { RV_X28, RV_X10 };
	static const cg_reg mixed_defs[] = { RV_X7 };
	static const cg_reg mixed_clobbers[] = { RV_X5, RV_X6 };
	static const cg_reg match_uses[] = { RV_X5 };
	static const cg_reg match_defs[] = { RV_X5 };
	static const cg_reg match_clobbers[] = { RV_X9, RV_F8 };
	static const cg_reg float_uses[] = { RV_F1, RV_F2 };
	static const cg_reg float_defs[] = { RV_F0 };
	struct fixture fx;
	const struct cg_inst *inst;

	/* One output: the register is stored to the slot after the statement. */
	fixture_parse(&fx, time_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	compare_lowered("asm output", &fx, time_expected);
	inst = NULL;
	if (fx.lowered)
		inst = find_instruction(&fx.func, RV_ASM, 0);

	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK(inst->inline_asm != NULL);
		CHECK_U64(inst->operand_count, 0);
		CHECK_STR(inst->inline_asm->text, "rdtime %0");
		CHECK_U64(inst->inline_asm->operand_count, 1);
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, RV_X5, 8, 0);
		check_asm_lists(inst->inline_asm, NULL, 0, time_defs, 1, NULL, 0);
		CHECK_U64(fx.func.used_callee_saved, 0);
	}

	fixture_close(&fx);

	/* An early output, a register input, a memory input and two clobbers: the clobbers are avoided, and the memory operand holds its address. */
	fixture_parse(&fx, mixed_ir);
	if (fx.parsed)
		fixture_lower(&fx, "g");

	compare_lowered("asm registers", &fx, mixed_expected);
	inst = NULL;
	if (fx.lowered)
		inst = find_instruction(&fx.func, RV_ASM, 0);

	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->inline_asm->operand_count, 3);
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, RV_X7, 8, 0);
		check_asm_operand(inst->inline_asm, 1, CG_ASM_REG, RV_X28, 8, 0);
		check_asm_operand(inst->inline_asm, 2, CG_ASM_MEM, RV_X10, 8, 0);
		check_asm_lists(inst->inline_asm, mixed_uses, 2, mixed_defs, 1, mixed_clobbers, 2);
	}

	fixture_close(&fx);

	/* A matching input shares the register of its output, an immediate is written as it is, and the callee-saved registers the statement destroys are recorded for the prologue. */
	fixture_parse(&fx, match_ir);
	if (fx.parsed)
		fixture_lower(&fx, "h");

	compare_lowered("asm match", &fx, match_expected);
	inst = NULL;
	if (fx.lowered)
		inst = find_instruction(&fx.func, RV_ASM, 0);

	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->inline_asm->operand_count, 3);
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, RV_X5, 4, 0);
		check_asm_operand(inst->inline_asm, 1, CG_ASM_REG, RV_X5, 4, 0);
		check_asm_operand(inst->inline_asm, 2, CG_ASM_IMM, CG_REG_NONE, 0, 40);
		check_asm_lists(inst->inline_asm, match_uses, 1, match_defs, 1, match_clobbers, 2);
		CHECK_U64(fx.func.used_callee_saved, ((uint64_t)1 << RV_X9) | ((uint64_t)1 << RV_F8));
	}

	fixture_close(&fx);

	/* Floating registers: the output and the inputs are in floating registers, in the order of the table. */
	fixture_parse(&fx, float_ir);
	if (fx.parsed)
		fixture_lower(&fx, "d");

	compare_lowered("asm floating", &fx, float_expected);
	inst = NULL;
	if (fx.lowered)
		inst = find_instruction(&fx.func, RV_ASM, 0);

	CHECK(inst != NULL);
	if (inst != NULL) {
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, RV_F0, 8, 0);
		check_asm_operand(inst->inline_asm, 1, CG_ASM_REG, RV_F1, 8, 0);
		check_asm_operand(inst->inline_asm, 2, CG_ASM_REG, RV_F2, 8, 0);
		check_asm_lists(inst->inline_asm, float_uses, 2, float_defs, 1, NULL, 0);
	}

	fixture_close(&fx);

	/* A floating input matching a floating output shares its register. */
	fixture_parse(&fx, float_match_ir);
	if (fx.parsed)
		fixture_lower(&fx, "m");

	compare_lowered("asm floating match", &fx, float_match_expected);
	inst = NULL;
	if (fx.lowered)
		inst = find_instruction(&fx.func, RV_ASM, 0);

	CHECK(inst != NULL);
	if (inst != NULL) {
		check_asm_operand(inst->inline_asm, 0, CG_ASM_REG, RV_F0, 8, 0);
		check_asm_operand(inst->inline_asm, 1, CG_ASM_REG, RV_F0, 8, 0);
		check_asm_lists(inst->inline_asm, float_match_uses, 1, float_match_defs, 1, NULL, 0);
	}

	fixture_close(&fx);
}

/* Checks that an inline assembly statement that needs more registers than the target has is refused. */
static void
test_rv_lower_asm_no_register(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"x\" (out r.i64 [v2], in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1, in r.i64 v1) !volatile",
		"  ret",
		"}",
		NULL
	};

	expect_refused("asm without registers", ir);
}

/* Checks rv every ir opcode covered: every IR operation that has a lowering was lowered by a test of this file. */
static void
test_rv_every_ir_opcode_covered(void)
{
	unsigned char skipped[IR_UNREACHABLE + 1];
	unsigned op;

	/* The bit rotation pass makes rotl only for x86_64 and arm64, so this target has no lowering for it. */
	memset(skipped, 0, sizeof(skipped));
	skipped[IR_ROTL] = 1;

	/* Every operation was lowered. */
	for (op = 0;
	     op <= IR_UNREACHABLE;
	     op++) {
		if (skipped[op])
			continue;

		if (!covered_operations[op])
			printf("  no lowering test for %s\n", ir_op_name((enum ir_op)op));

		CHECK_U64(covered_operations[op], 1);
	}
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

/* Checks rv register classes: the order the allocator takes registers in, the scratch registers, and which registers survive a call. */
static void
test_rv_register_classes(void)
{
	static const cg_reg general_allocatable[23] = {
		RV_X5, RV_X6, RV_X7, RV_X28,
		RV_X10, RV_X11, RV_X12, RV_X13, RV_X14, RV_X15, RV_X16, RV_X17,
		RV_X9, RV_X18, RV_X19, RV_X20, RV_X21, RV_X22, RV_X23, RV_X24, RV_X25, RV_X26, RV_X27
	};
	static const cg_reg general_scratch[2] = { RV_X30, RV_X31 };
	static const cg_reg floating_allocatable[30] = {
		RV_F0, RV_F1, RV_F2, RV_F3, RV_F4, RV_F5, RV_F6, RV_F7,
		RV_F10, RV_F11, RV_F12, RV_F13, RV_F14, RV_F15, RV_F16, RV_F17,
		RV_F28, RV_F29,
		RV_F8, RV_F9, RV_F18, RV_F19, RV_F20, RV_F21, RV_F22, RV_F23, RV_F24, RV_F25, RV_F26, RV_F27
	};
	static const cg_reg floating_scratch[2] = { RV_F30, RV_F31 };
	const struct cg_reg_class *general;
	const struct cg_reg_class *floating;
	uint64_t saved;
	unsigned number;
	unsigned other;

	CHECK(rv_cg_target_ops.target == &zc_target_riscv64);
	CHECK(rv_cg_target_ops.lower_function == rv_lower_function);
	CHECK(rv_cg_target_ops.operand_info == rv_operand_info);
	CHECK(rv_cg_target_ops.successors == rv_successors);
	CHECK(rv_cg_target_ops.spill_code == rv_spill_code);
	CHECK(rv_cg_target_ops.finish_frame == rv_finish_frame);
	CHECK(rv_cg_target_ops.emit_body == rv_emit_body);
	CHECK(rv_cg_target_ops.register_name == rv_register_name);
	CHECK(cg_target_ops_for(ZC_ARCH_RISCV64) == &rv_cg_target_ops);
	CHECK_U64(rv_cg_target_ops.class_count, 2);
	general = &rv_cg_target_ops.classes[RV_CLASS_GPR];
	floating = &rv_cg_target_ops.classes[RV_CLASS_FPR];
	CHECK_U64(general->spill_size, 8);
	CHECK_U64(floating->spill_size, 8);

	/* The caller-saved registers come first, so that a leaf function saves nothing. */
	check_register_list("general allocatable", general->allocatable, general_allocatable, 23);
	check_register_list("general scratch", general->scratch, general_scratch, 2);
	check_register_list("floating allocatable", floating->allocatable, floating_allocatable, 30);
	check_register_list("floating scratch", floating->scratch, floating_scratch, 2);

	/* s1 to s11 survive a call; s0 is the frame pointer and is saved by the prologue, so it is in no list. */
	saved = 0;
	for (number = 1;
	     number <= 11;
	     number++) {
		if (number == 1)
			saved |= (uint64_t)1 << RV_X9;
		else
			saved |= (uint64_t)1 << (RV_X18 + number - 2);
	}

	CHECK_U64(general->callee_saved, saved);
	CHECK_U64(general->callee_saved & ((uint64_t)1 << RV_X8), 0);

	/* fs0 to fs11 survive a call. */
	saved = ((uint64_t)1 << RV_F8) | ((uint64_t)1 << RV_F9);
	for (number = 18;
	     number <= 27;
	     number++)
		saved |= (uint64_t)1 << (RV_F0 + number);

	CHECK_U64(floating->callee_saved, saved);

	/* An allocatable register is not reserved: not zero, ra, sp, gp, tp, s0, t4, t5 or t6, and not a scratch register; no register is listed twice. */
	for (number = 0;
	     general->allocatable[number] != CG_REG_NONE;
	     number++) {
		CHECK(general->allocatable[number] != RV_ZERO);
		CHECK(general->allocatable[number] != RV_RA);
		CHECK(general->allocatable[number] != RV_SP);
		CHECK(general->allocatable[number] != RV_GP);
		CHECK(general->allocatable[number] != RV_TP);
		CHECK(general->allocatable[number] != RV_S0);
		CHECK(general->allocatable[number] != RV_T4);
		CHECK(general->allocatable[number] != RV_T5);
		CHECK(general->allocatable[number] != RV_T6);
		for (other = number + 1;
		     general->allocatable[other] != CG_REG_NONE;
		     other++)
			CHECK(general->allocatable[number] != general->allocatable[other]);
	}

	for (number = 0;
	     floating->allocatable[number] != CG_REG_NONE;
	     number++) {
		CHECK(floating->allocatable[number] != RV_FT10);
		CHECK(floating->allocatable[number] != RV_FT11);
		for (other = number + 1;
		     floating->allocatable[other] != CG_REG_NONE;
		     other++)
			CHECK(floating->allocatable[number] != floating->allocatable[other]);
	}
}

/* Allocates registers for a lowered function with the target's own tables, lays out its frame and checks the machine rules of the result. */
static void
check_allocates(
	const char *name,
	const char *const *ir_lines,
	const char *function)
{
	struct fixture fx;
	int status;

	fixture_parse(&fx, ir_lines);
	if (fx.parsed)
		fixture_lower(&fx, function);

	if (fx.lowered) {
		status = cg_allocate(&fx.func, &rv_cg_target_ops, 1, &fx.diag);
		if (status != 0)
			printf("  in case %s\n", name);

		CHECK_I64(status, 0);
		if (status == 0) {
			rv_finish_frame(&fx.func);
			status = cg_verify(&fx.func, &rv_cg_target_ops, 1, &fx.diag);
			if (status != 0)
				printf("  in case %s\n", name);

			CHECK_I64(status, 0);
		}
	}

	fixture_close(&fx);
}

/* Checks rv lower allocates with target tables: the code the selection makes is accepted by allocation and the frame layout of this target. */
static void
test_rv_lower_allocates_with_target_tables(void)
{
	static const char *const operations_ir[] = {
		"func $f global (i32 v1, i32 v2, i64 v3) -> i64 {",
		"b0:",
		"  v4 = add.i32 v1, v2",
		"  v5 = mul.i32 v4, v1",
		"  v6 = icmp.slt.i32 v5, v2",
		"  cbr v6, b1, b2",
		"b1:",
		"  v7 = sext.i64.i32 v5",
		"  v8 = add.i64 v7, v3",
		"  ret v8",
		"b2:",
		"  switch.i32 v4 [1: b1, 2: b1, 3: b1, 5: b1] default b3",
		"b3:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const call_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:f64",
		"agg A1 size 24 align 8",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 16 align 8 taken",
		"  slot s1 size 24 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  call.void $g(blk A0 v1, blk A1 v2, i32 7)",
		"  memcpy [v1], [v2] size 200 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const variadic_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"agg A1 size 24 align 8",
		"func $g global (i64 v1, i64 v2, ...) -> f64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  vastart [v3]",
		"  v4 = vaarg.f64 [v3]",
		"  vaarg.blk A0 [v3], [v1]",
		"  vaarg.blk A1 [v3], [v2]",
		"  ret v4",
		"}",
		NULL
	};

	check_allocates("operations", operations_ir, "f");
	check_allocates("calls and copies", call_ir, "f");
	check_allocates("variadic", variadic_ir, "g");
}

/* Checks load+extend fusion on riscv64: lbu/lhu/lwu/lb/lh/lw, volatile, and non-fusion including unaligned loads. */
static void
test_rv_lower_load_extend_fusion(void)
{
	static const char *const fused_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = load.i8 [v1] align 1",
		"  v3 = zext.i32.i8 v2",
		"  v4 = load.i16 [v1] align 2 !volatile",
		"  v5 = zext.i64.i16 v4",
		"  v6 = load.i32 [v1] align 4",
		"  v7 = zext.i64.i32 v6",
		"  v8 = load.i8 [v1] align 1",
		"  v9 = sext.i64.i8 v8",
		"  v10 = sext.i64.i32 v3",
		"  v11 = add.i64 v5, v7",
		"  v12 = add.i64 v11, v9",
		"  v13 = add.i64 v12, v10",
		"  ret v13",
		"}",
		NULL
	};
	static const char *const unfused_ir[] = {
		"func $g global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = load.i8 [v1] align 1",
		"  store.i8 [v1], 1 align 1",
		"  v3 = zext.i64.i8 v2",
		"  v4 = load.i8 [v1] align 1",
		"  v5 = zext.i64.i8 v4",
		"  v6 = sext.i64.i8 v4",
		"  v7 = load.i8 [v1] align 1",
		"  v7 = copy.i8 3",
		"  v8 = zext.i64.i8 v7",
		"  v9 = load.i16 [v1] align 1",
		"  v10 = zext.i64.i16 v9",
		"  v11 = load.i8 [v1] align 1",
		"  br b1",
		"b1:",
		"  v12 = zext.i64.i8 v11",
		"  v13 = add.i64 v3, v5",
		"  v14 = add.i64 v13, v8",
		"  v15 = add.i64 v14, v10",
		"  v16 = add.i64 v15, v12",
		"  ret v16",
		"}",
		NULL
	};
	struct fixture fx;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned lbu_count;
	unsigned lhu_count;
	unsigned lwu_count;
	unsigned lb_count;
	unsigned andi_255_count;
	int status;

	/* Fused cases produce lbu, lhu, lwu, lb without andi 255. */
	fixture_parse(&fx, fused_ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_DROP_EXTEND;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = rv_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			block = cg_block_at(&fx.func, 1);
			lbu_count = 0;
			lhu_count = 0;
			lwu_count = 0;
			lb_count = 0;
			andi_255_count = 0;
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode == RV_LBU)
					lbu_count++;
				else if (inst->opcode == RV_LHU)
					lhu_count++;
				else if (inst->opcode == RV_LWU)
					lwu_count++;
				else if (inst->opcode == RV_LB)
					lb_count++;
				else if (inst->opcode == RV_ANDI && inst->op[2].u.imm == 255)
					andi_255_count++;
			}

			CHECK_U64(lbu_count, 1);
			CHECK_U64(lhu_count, 1);
			CHECK_U64(lwu_count, 1);
			CHECK_U64(lb_count, 1);
			CHECK_U64(andi_255_count, 0);
		}
	}

	fixture_close(&fx);

	/* Unfused cases (store between, 2 uses, 2 defs, align < size, different block) keep separate extensions. */
	fixture_parse(&fx, unfused_ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "g");
		fx.ir->passes = IR_PASS_DROP_EXTEND;
		cg_func_init(&fx.func, &fx.arena, "g");
		status = rv_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			lbu_count = 0;
			lhu_count = 0;
			andi_255_count = 0;
			for (block_number = 0;
			     block_number < cg_block_count(&fx.func);
			     block_number++) {
				block = cg_block_at(&fx.func, block_number);
				for (inst_number = 0;
				     inst_number < cg_inst_count(block);
				     inst_number++) {
					inst = cg_inst_at(block, inst_number);
					if (inst->opcode == RV_LBU)
						lbu_count++;
					else if (inst->opcode == RV_LHU)
						lhu_count++;
					else if (inst->opcode == RV_ANDI && inst->op[2].u.imm == 255)
						andi_255_count++;
				}
			}

			/* Unaligned i16 uses two lbu; the four unfused zext.i8 emit four andi 255; no lhu. */
			CHECK_U64(lbu_count, 2);
			CHECK_U64(lhu_count, 0);
			CHECK_U64(andi_255_count, 4);
		}
	}

	fixture_close(&fx);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs first, so that no lowering has filled the call tables yet. */
	test_rv_operand_info_every_opcode();

	/* Runs the tests in the order they are written. */
	test_rv_lower_add_i32_addw();
	test_rv_lower_add_imm_range();
	test_rv_lower_i8_canonical();
	test_rv_lower_sdiv_rem_widths();
	test_rv_lower_udiv_i8_zext();
	test_rv_lower_shifts();
	test_rv_lower_icmp_all_conditions();
	test_rv_lower_icmp_fused_branch();
	test_rv_lower_sext_zext_trunc();
	test_rv_lower_load_store_sizes();
	test_rv_lower_misaligned_access();
	test_rv_lower_misaligned_parts();
	test_rv_lower_large_offset();
	test_rv_lower_global_local_vs_got();
	test_rv_lower_call_direct();
	test_rv_lower_call_indirect();
	test_rv_lower_call_variadic();
	test_rv_lower_call_struct_float_int();
	test_rv_lower_return_struct_hidden();
	test_rv_lower_switch_table();
	test_rv_lower_switch_chain();
	test_rv_lower_memcpy_inline_and_call();
	test_rv_lower_alloca();
	test_rv_lower_vastart_vaarg();
	test_rv_lower_errors();
	test_rv_successors();
	test_rv_constant_steps();
	test_rv_register_classes();
	test_rv_lower_allocates_with_target_tables();
	test_rv_lower_floating_operations();
	test_rv_lower_c17_operations();
	test_rv_lower_frameaddr();
	test_rv_lower_retaddr();
	test_rv_lower_mulh();
	test_rv_lower_asm();
	test_rv_lower_asm_register_variable();
	test_rv_lower_asm_no_register();
	test_rv_lower_load_extend_fusion();
	test_rv_every_ir_opcode_covered();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_isel");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
