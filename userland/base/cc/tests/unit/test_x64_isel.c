/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of x86_64 instruction selection.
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
#include "x86_64/x64.h"

/* The names of the MIR opcodes, indexed by the opcode. */
static const char *const opcode_names[X64_OP_LIMIT] = {
	"?",
	"MOV", "MOVABS", "MOVSX", "MOVZX", "ZEXT32", "ZERO", "LEA",
	"ADD", "SUB", "AND", "OR", "XOR", "CMP", "TEST",
	"IMUL2", "IMUL3", "NEG", "NOT", "SHL", "SHR", "SAR",
	"CQTO", "CLTD", "IDIV", "DIV", "SETCC",
	"JCC", "JMP", "JMP_TABLE", "JT_TARGET", "CALL", "RET",
	"PUSH", "POP", "ALLOCA_ADDR",
	"MOVSS", "MOVSD", "MOVAPS", "MOVQ_TO_GPR", "MOVQ_TO_XMM",
	"ADDSS", "ADDSD", "SUBSS", "SUBSD", "MULSS", "MULSD", "DIVSS", "DIVSD",
	"UCOMISS", "UCOMISD", "XMM_ZERO",
	"CVTSI2SS", "CVTSI2SD", "CVTTSS2SI", "CVTTSD2SI", "CVTSS2SD", "CVTSD2SS",
	"FLD", "FSTP", "FILD", "FISTP", "FARITH", "FCHS", "FUCOMIP", "FPOP",
	"FNSTCW", "FLDCW",
	"XCHG", "LOCK_XADD", "LOCK_CMPXCHG", "LOCK_ADD", "LOCK_AND", "LOCK_OR", "LOCK_XOR",
	"MFENCE", "TLS_GD", "FS_BASE", "ASM", "UD2", "MUL1", "IMUL1", "ROL"
};

/* The names of the physical registers, indexed by the register number of the target. */
static const char *const register_names[34] = {
	"?",
	"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
	"r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
	"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
	"xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15",
	"rip"
};

/* The suffixes of the condition codes, indexed by the code. */
static const char *const condition_names[16] = {
	"O", "NO", "B", "AE", "E", "NE", "BE", "A", "S", "NS", "P", "NP", "L", "GE", "LE", "G"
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
	const struct cg_operand *operand;
	const struct ir_symbol *symbol;
	const char *reference;
	unsigned long packed;

	operand = &inst->op[position];

	/* The condition of a jump or a set, the mask of a return and the packed registers of a call are not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == X64_JCC && position == 0) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == X64_SETCC && position == 1) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == X64_RET) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == X64_CALL) {
		packed = (unsigned long)operand->u.imm;
		zc_buf_printf(out, "{gp=%lu sse=%lu al=%lu stack=%lu}", packed & 15UL, (packed >> 4) & 15UL, (packed >> 8) & 1UL, packed >> 16);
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
			symbol = ir_symbol_at(module, operand->u.mem.symbol - 1);
			zc_buf_printf(out, "$%s", symbol->name);
		} else {
			print_register(out, operand->u.mem.base);
			if (operand->u.mem.index != CG_REG_NONE) {
				zc_buf_putc(out, '+');
				print_register(out, operand->u.mem.index);
				zc_buf_printf(out, "*%u", operand->u.mem.scale);
			}
		}

		zc_buf_printf(out, "%+ld", (long)operand->u.mem.disp);
		if (operand->u.mem.symbol != 0) {
			reference = "pcrel";
			if (operand->u.mem.ref == CG_REF_GOT)
				reference = "got";

			zc_buf_printf(out, " %s", reference);
		}

		zc_buf_printf(out, "].%u", operand->size);
		break;

	case CG_OPD_SYM:
		symbol = ir_symbol_at(module, operand->u.sym.symbol - 1);
		reference = "pcrel";
		if (operand->u.sym.ref == CG_REF_CALL)
			reference = "call";

		zc_buf_printf(out, "$%s %s", symbol->name, reference);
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

/* Joins lines (ended by NULL) into one text, each ended by a newline, and ends it with a NUL. */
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

/* Parses IR text into a fresh module of the x86_64 target; the lines end with NULL. */
static void
fixture_parse(
	struct fixture *fx,
	const char *const *lines)
{
	struct zc_buf text;
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_x64_isel", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_x86_64, &fx->diag);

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
	status = x64_lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, &x64_cg_target_ops);
	status = cg_verify(&fx->func, &x64_cg_target_ops, 0, &fx->diag);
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

/* Writes the lines of the entry block of a variadic function that save the argument registers into its save area. */
static void
append_save_area_lines(
	struct zc_buf *out,
	unsigned slot)
{
	static const char *const general_names[6] = { "rdi", "rsi", "rdx", "rcx", "r8", "r9" };
	unsigned number;

	/* The six general registers, eight bytes each. */
	for (number = 0;
	     number < 6;
	     number++)
		zc_buf_printf(out, "0: MOV [s%u+%u].8, %%%s.8\n", slot, 8 * number, general_names[number]);

	/* The eight XMM registers, sixteen bytes each, after the general ones. */
	for (number = 0;
	     number < 8;
	     number++)
		zc_buf_printf(out, "0: MOVAPS [s%u+%u].16, %%xmm%u.16\n", slot, 48 + 16 * number, number);
}

/* Lowers a function and compares its machine code with the expected lines; save_slot is the slot of the variadic save area, or -1. */
static void
expect_function(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	int save_slot,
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
		if (save_slot >= 0)
			append_save_area_lines(&expected, (unsigned)save_slot);

		join_lines(&expected, expected_lines);
		zc_buf_putc(&expected, 0);
		compare_text(name, (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);
	}

	fixture_close(&fx);
}

/* Returns the first instruction of a machine function with an opcode, or NULL. */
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

	x64_operand_info(inst, info);
}

/* Checks lower add i32: the two-address form of each integer operation, copies, and a result that is also the second operand. */
static void
test_lower_add_i32(void)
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
		"0: MOV v0.4, %rdi.4",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: MOV v2.8, v0.8",
		"1: ADD v2.4, v1.4",
		"1: MOV v3.8, v2.8",
		"1: SUB v3.4, $5",
		"1: MOV v4.8, v3.8",
		"1: AND v4.4, v0.4",
		"1: MOV v5.8, v4.8",
		"1: OR v5.4, v1.4",
		"1: MOV v6.8, v5.8",
		"1: XOR v6.4, v2.4",
		"1: MOV v7.8, v6.8",
		"1: NEG v7.4",
		"1: MOV v8.8, v7.8",
		"1: NOT v8.4",
		"1: MOV v9.4, v8.4",
		"1: MOV v10.4, $7",
		"1: MOV v11.8, v9.8",
		"1: ADD v11.4, v10.4",
		"1: JMP b2",
		"2: MOV %rax.4, v11.4",
		"2: RET mask=1",
		NULL
	};
	static const char *const hazard_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v2 = sub.i32 v1, v2",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const hazard_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: MOV v2.8, v0.8",
		"1: SUB v2.4, v1.4",
		"1: MOV v1.4, v2.4",
		"1: MOV %rax.4, v1.4",
		"1: RET mask=1",
		NULL
	};

	static const char *const same_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v1 = add.i32 v1, v1",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const same_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: ADD v0.4, v0.4",
		"1: MOV %rax.4, v0.4",
		"1: RET mask=1",
		NULL
	};

	/* Every two-address operation copies the first operand into its result; an immediate second operand is part of the instruction. */
	expect_function("operations", operations_ir, "f", -1, operations_expected);

	/* A result that is also the second operand must not be overwritten by the copy of the first: the operation is done in a new register. */
	expect_function("result is second operand", hazard_ir, "f", -1, hazard_expected);

	/* A result that is both operands is operated on in place. */
	expect_function("result is both operands", same_ir, "f", -1, same_expected);
}

/* Checks lower mul i8: 8-bit multiplication in 32 bits, and the immediate forms of the others. */
static void
test_lower_mul_i8(void)
{
	static const char *const reg_ir[] = {
		"func $f global (i8 v1, i8 v2) -> i8 {",
		"b0:",
		"  v3 = mul.i8 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const reg_expected[] = {
		"0: MOV v0.1, %rdi.1",
		"0: MOV v1.1, %rsi.1",
		"0: JMP b1",
		"1: MOVSX v3.4, v0.1",
		"1: MOVSX v4.4, v1.1",
		"1: IMUL2 v3.4, v4.4",
		"1: MOV v2.1, v3.1",
		"1: MOV %rax.1, v2.1",
		"1: RET mask=1",
		NULL
	};
	static const char *const imm_ir[] = {
		"func $f global (i8 v1) -> i8 {",
		"b0:",
		"  v2 = mul.i8 v1, 3",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const imm_expected[] = {
		"0: MOV v0.1, %rdi.1",
		"0: JMP b1",
		"1: MOVSX v2.4, v0.1",
		"1: IMUL3 v3.4, v2.4, $3",
		"1: MOV v1.1, v3.1",
		"1: MOV %rax.1, v1.1",
		"1: RET mask=1",
		NULL
	};
	static const char *const wide_ir[] = {
		"func $f global (i32 v1, i32 v2, i64 v3) -> i64 {",
		"b0:",
		"  v4 = mul.i32 v1, v2",
		"  v5 = mul.i32 v4, 10",
		"  v6 = mul.i64 v3, 0x100000000",
		"  v7 = mul.i64 v3, 12",
		"  v8 = mul.i64 3, v3",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const wide_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: MOV v1.4, %rsi.4",
		"0: MOV v2.8, %rdx.8",
		"0: JMP b1",
		"1: MOV v3.8, v0.8",
		"1: IMUL2 v3.4, v1.4",
		"1: IMUL3 v4.4, v3.4, $10",
		"1: MOVABS v8.8, $4294967296",
		"1: MOV v5.8, v2.8",
		"1: IMUL2 v5.8, v8.8",
		"1: IMUL3 v6.8, v2.8, $12",
		"1: IMUL3 v7.8, v2.8, $3",
		"1: MOV %rax.8, v6.8",
		"1: RET mask=1",
		NULL
	};

	/* An 8-bit product is made in 32 bits and its low byte kept. */
	expect_function("i8 registers", reg_ir, "f", -1, reg_expected);
	expect_function("i8 immediate", imm_ir, "f", -1, imm_expected);

	/* A factor that fits an immediate uses the three-operand form; one that does not goes through a register. */
	expect_function("wide", wide_ir, "f", -1, wide_expected);
}

/* Checks lower sdiv i64: the dividend in rax, the sign in rdx, the quotient or the remainder out. */
static void
test_lower_sdiv_i64(void)
{
	static const char *const quotient_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = sdiv.i64 v1, v2",
		"  v4 = srem.i64 v1, v2",
		"  v5 = add.i64 v3, v4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const quotient_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.8, %rsi.8",
		"0: JMP b1",
		"1: MOV %rax.8, v0.8",
		"1: CQTO %rdx.8, %rax.8",
		"1: IDIV %rax.8, %rdx.8, v1.8",
		"1: MOV v2.8, %rax.8",
		"1: MOV %rax.8, v0.8",
		"1: CQTO %rdx.8, %rax.8",
		"1: IDIV %rax.8, %rdx.8, v1.8",
		"1: MOV v3.8, %rdx.8",
		"1: MOV v4.8, v2.8",
		"1: ADD v4.8, v3.8",
		"1: MOV %rax.8, v4.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = sdiv.i32 v1, 7",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: MOV v2.4, $7",
		"1: MOV %rax.4, v0.4",
		"1: CLTD %rdx.4, %rax.4",
		"1: IDIV %rax.4, %rdx.4, v2.4",
		"1: MOV v1.4, %rax.4",
		"1: MOV %rax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const narrow_ir[] = {
		"func $f global (i8 v1, i8 v2) -> i8 {",
		"b0:",
		"  v3 = sdiv.i8 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MOV v0.1, %rdi.1",
		"0: MOV v1.1, %rsi.1",
		"0: JMP b1",
		"1: MOVSX v3.4, v0.1",
		"1: MOVSX v4.4, v1.1",
		"1: MOV %rax.4, v3.4",
		"1: CLTD %rdx.4, %rax.4",
		"1: IDIV %rax.4, %rdx.4, v4.4",
		"1: MOV v2.1, %rax.1",
		"1: MOV %rax.1, v2.1",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;
	const struct cg_inst *divide;
	struct cg_operand_info info;

	/* 64-bit signed division and remainder. */
	expect_function("quotient and remainder", quotient_ir, "f", -1, quotient_expected);

	/* A constant divisor is in a register first. */
	expect_function("constant divisor", constant_ir, "f", -1, constant_expected);

	/* An 8-bit division is done in 32 bits. */
	expect_function("i8", narrow_ir, "f", -1, narrow_expected);

	/* The divide reads and writes rax and rdx and reads the divisor: the fixed registers are reported for the allocator. */
	fixture_parse(&fx, quotient_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		divide = find_instruction(&fx.func, X64_IDIV, 0);
		CHECK(divide != NULL);
		if (divide != NULL) {
			ask_operand_info(divide, &info);
			CHECK_U64(info.flags[0], CG_USE | CG_DEF);
			CHECK_U64(info.flags[1], CG_USE | CG_DEF);
			CHECK_U64(info.flags[2], CG_USE);
			CHECK_U64(info.fixed[0], X64_RAX);
			CHECK_U64(info.fixed[1], X64_RDX);
		}
	}

	fixture_close(&fx);
}

/* Checks lower udiv i16: the upper half of the dividend is a zero made by an instruction that reads nothing. */
static void
test_lower_udiv_i16(void)
{
	static const char *const ir[] = {
		"func $f global (i16 v1, i16 v2) -> i16 {",
		"b0:",
		"  v3 = udiv.i16 v1, v2",
		"  v4 = urem.i16 v1, v2",
		"  v5 = add.i16 v3, v4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.2, %rdi.2",
		"0: MOV v1.2, %rsi.2",
		"0: JMP b1",
		"1: MOVZX v5.4, v0.2",
		"1: MOVZX v6.4, v1.2",
		"1: MOV %rax.4, v5.4",
		"1: ZERO %rdx.4",
		"1: DIV %rax.4, %rdx.4, v6.4",
		"1: MOV v2.2, %rax.2",
		"1: MOVZX v7.4, v0.2",
		"1: MOVZX v8.4, v1.2",
		"1: MOV %rax.4, v7.4",
		"1: ZERO %rdx.4",
		"1: DIV %rax.4, %rdx.4, v8.4",
		"1: MOV v3.2, %rdx.2",
		"1: MOV v4.8, v2.8",
		"1: ADD v4.2, v3.2",
		"1: MOV %rax.2, v4.2",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;
	const struct cg_inst *zero;
	struct cg_operand_info info;

	/* Unsigned 16-bit division and remainder are done in 32 bits, zero-extended. */
	expect_function("u16", ir, "f", -1, expected);

	/* The ZERO of rdx only writes: nothing makes rdx live from the entry of the function. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		zero = find_instruction(&fx.func, X64_ZERO, 0);
		CHECK(zero != NULL);
		if (zero != NULL) {
			ask_operand_info(zero, &info);
			CHECK_U64(info.flags[0], CG_DEF);
			CHECK_U64(info.flags[1], 0);
			CHECK_U64(info.is_copy, 0);
		}
	}

	fixture_close(&fx);
}

/* Checks lower shift variable: the count in cl, or an immediate. */
static void
test_lower_shift_variable(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = shl.i32 v1, v2",
		"  v4 = lshr.i32 v3, 3",
		"  v5 = ashr.i32 v4, v2",
		"  v6 = shl.i32 v5, 35",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: MOV %rcx.8, v1.8",
		"1: MOV v2.8, v0.8",
		"1: SHL v2.4, %rcx.1",
		"1: MOV v3.8, v2.8",
		"1: SHR v3.4, $3",
		"1: MOV %rcx.8, v1.8",
		"1: MOV v4.8, v3.8",
		"1: SAR v4.4, %rcx.1",
		"1: MOV v5.8, v4.8",
		"1: SHL v5.4, $3",
		"1: MOV %rax.4, v4.4",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;
	const struct cg_inst *shift;
	struct cg_operand_info info;

	/* A variable count goes to rcx before the value is copied; a constant count stays in the instruction. */
	expect_function("shifts", ir, "f", -1, expected);

	/* The count in a register must be cl, and the instruction with an immediate count fixes nothing. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		shift = find_instruction(&fx.func, X64_SHL, 0);
		CHECK(shift != NULL);
		if (shift != NULL) {
			ask_operand_info(shift, &info);
			CHECK_U64(info.fixed[1], X64_RCX);
			CHECK_U64(info.flags[0], CG_USE | CG_DEF);
			CHECK_U64(info.flags[1], CG_USE);
		}

		shift = find_instruction(&fx.func, X64_SHR, 0);
		CHECK(shift != NULL);
		if (shift != NULL) {
			ask_operand_info(shift, &info);
			CHECK_U64(info.fixed[1], CG_REG_NONE);
		}
	}

	fixture_close(&fx);
}

/* Checks lower icmp fused branch: one compare and one conditional jump, and no fusion when the result has another use. */
static void
test_lower_icmp_fused_branch(void)
{
	static const char *const fused_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const fused_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: CMP v0.4, v1.4",
		"1: JCC L, b2",
		"1: JMP b3",
		"2: MOV %rax.4, $1",
		"2: RET mask=1",
		"3: MOV %rax.4, $2",
		"3: RET mask=1",
		NULL
	};
	static const char *const shared_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.eq.i32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const shared_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: CMP v0.4, v1.4",
		"1: SETCC v3.1, E",
		"1: MOVZX v2.4, v3.1",
		"1: TEST v2.4, v2.4",
		"1: JCC NE, b2",
		"1: JMP b3",
		"2: MOV %rax.4, v2.4",
		"2: RET mask=1",
		"3: MOV %rax.4, $0",
		"3: RET mask=1",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  cbr 1, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: JMP b1",
		"1: JMP b2",
		"2: MOV %rax.4, $1",
		"2: RET mask=1",
		"3: MOV %rax.4, $2",
		"3: RET mask=1",
		NULL
	};

	/* The compare and its branch are one compare and one jump on the condition. */
	expect_function("fused", fused_ir, "f", -1, fused_expected);

	/* A comparison whose value is used again keeps its register, and the branch tests it. */
	expect_function("shared result", shared_ir, "f", -1, shared_expected);

	/* A branch on a constant is a jump. */
	expect_function("constant condition", constant_ir, "f", -1, constant_expected);
}

/* Checks lower icmp value: 0 or 1 from the flags, for the signedness of each condition. */
static void
test_lower_icmp_value(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.ult.i64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.8, %rsi.8",
		"0: JMP b1",
		"1: CMP v0.8, v1.8",
		"1: SETCC v3.1, B",
		"1: MOVZX v2.4, v3.1",
		"1: MOV %rax.4, v2.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const conditions_ir[] = {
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
	static const char *const expected_conditions[10] = { "E", "NE", "L", "LE", "G", "GE", "B", "BE", "A", "AE" };
	struct fixture fx;
	const struct cg_inst *set;
	unsigned number;

	/* A comparison that is not fused sets a byte from the flags and widens it. */
	expect_function("unsigned less", ir, "f", -1, expected);

	/* Each of the ten conditions is the code of its signedness. */
	fixture_parse(&fx, conditions_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		for (number = 0;
		     number < 10;
		     number++) {
			set = find_instruction(&fx.func, X64_SETCC, number);
			CHECK(set != NULL);
			if (set != NULL)
				CHECK_STR(condition_names[set->op[1].u.imm & 15], expected_conditions[number]);
		}
	}

	fixture_close(&fx);
}

/* Checks lower icmp immediate left: a constant first operand is moved to a register, since a compare takes none there. */
static void
test_lower_icmp_immediate_left(void)
{
	static const char *const left_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.sgt.i32 5, v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const left_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: MOV v2.4, $5",
		"1: CMP v2.4, v0.4",
		"1: SETCC v3.1, G",
		"1: MOVZX v1.4, v3.1",
		"1: MOV %rax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const wide_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.eq.i64 v1, 0x100000000",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const wide_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOVABS v2.8, $4294967296",
		"1: CMP v0.8, v2.8",
		"1: SETCC v3.1, E",
		"1: MOVZX v1.4, v3.1",
		"1: MOV %rax.4, v1.4",
		"1: RET mask=1",
		NULL
	};

	/* The constant is moved first. */
	expect_function("constant first", left_ir, "f", -1, left_expected);

	/* A constant second operand that does not fit 32 bits is also moved to a register. */
	expect_function("wide constant second", wide_ir, "f", -1, wide_expected);
}

/* Checks lower const zero def only: zero is made by an instruction that reads nothing; the other constants by the shortest move. */
static void
test_lower_const_zero_def_only(void)
{
	static const char *const ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = const.i32 0",
		"  v2 = const.i32 -1",
		"  v3 = const.i64 5",
		"  v4 = const.i64 0x123456789",
		"  v5 = const.i64 0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: ZERO v0.4",
		"1: MOV v1.4, $-1",
		"1: MOV v2.8, $5",
		"1: MOVABS v3.8, $4886718345",
		"1: ZERO v4.4",
		"1: MOV %rax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;
	const struct cg_inst *zero;
	struct cg_operand_info info;

	expect_function("constants", ir, "f", -1, expected);

	/* The zero is a definition only: its register is not live before it. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		zero = find_instruction(&fx.func, X64_ZERO, 0);
		CHECK(zero != NULL);
		if (zero != NULL) {
			ask_operand_info(zero, &info);
			CHECK_U64(info.flags[0], CG_DEF);
			CHECK_U64(info.flags[1], 0);
			CHECK_U64(info.flags[2], 0);
		}
	}

	fixture_close(&fx);
}

/* Checks lower immediate widths: an immediate is the signed value of the width of the operation, and a 64-bit one must fit 32 bits. */
static void
test_lower_immediate_widths(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i16 v2, i64 v3) -> i64 {",
		"b0:",
		"  v4 = add.i32 v1, -1",
		"  v5 = and.i16 v2, 0xffff",
		"  v6 = add.i64 v3, 0x80000000",
		"  v7 = add.i64 v3, -2147483648",
		"  v8 = add.i64 v3, -2147483649",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: MOV v1.2, %rsi.2",
		"0: MOV v2.8, %rdx.8",
		"0: JMP b1",
		"1: MOV v3.8, v0.8",
		"1: ADD v3.4, $-1",
		"1: MOV v4.8, v1.8",
		"1: AND v4.2, $-1",
		"1: MOVABS v8.8, $2147483648",
		"1: MOV v5.8, v2.8",
		"1: ADD v5.8, v8.8",
		"1: MOV v6.8, v2.8",
		"1: ADD v6.8, $-2147483648",
		"1: MOVABS v9.8, $-2147483649",
		"1: MOV v7.8, v2.8",
		"1: ADD v7.8, v9.8",
		"1: MOV %rax.8, v5.8",
		"1: RET mask=1",
		NULL
	};

	/* -1 in 32 bits and 0xffff in 16 bits are $-1; 0x80000000 in 64 bits is not an immediate but -2^31 is. */
	expect_function("widths", ir, "f", -1, expected);
}

/* Checks lower sext zext trunc: the extensions and the truncation, and that a 32-bit zero extension is not a copy that may be dropped. */
static void
test_lower_sext_zext_trunc(void)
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
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.1, %rdi.1",
		"0: MOV v1.4, %rsi.4",
		"0: MOV v2.8, %rdx.8",
		"0: JMP b1",
		"1: MOVSX v3.8, v1.4",
		"1: ZEXT32 v4.4, v1.4",
		"1: MOVZX v5.4, v0.1",
		"1: MOV v6.4, v2.4",
		"1: MOVSX v7.4, v0.1",
		"1: MOVZX v8.2, v0.1",
		"1: MOV v9.4, $255",
		"1: MOV v10.8, $-2",
		"1: MOV v11.1, $52",
		"1: MOVZX v12.4, v0.1",
		"1: MOV %rax.8, v3.8",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;
	const struct cg_inst *extension;
	struct cg_operand_info info;

	expect_function("conversions", ir, "f", -1, expected);

	/* A 32-bit move clears the upper half, so the zero extension is not a copy the allocator may remove. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		extension = find_instruction(&fx.func, X64_ZEXT32, 0);
		CHECK(extension != NULL);
		if (extension != NULL) {
			ask_operand_info(extension, &info);
			CHECK_U64(info.is_copy, 0);
			CHECK_U64(info.flags[0], CG_DEF);
			CHECK_U64(info.flags[1], CG_USE);
		}

		/* A full-width register move is a copy; the third move of the entry copies rdx, which is 8 bytes. */
		extension = find_instruction(&fx.func, X64_MOV, 2);
		CHECK(extension != NULL);
		if (extension != NULL) {
			ask_operand_info(extension, &info);
			CHECK_U64(info.is_copy, 1);
		}
	}

	fixture_close(&fx);
}

/* Checks lower load store sizes: each size, constants, floats, a long double, and addresses folded into the access. */
static void
test_lower_load_store_sizes(void)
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
		"  store.i64 [v1+32], 0x100000000 align 8",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const integer_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOV v1.1, [v0+0].1",
		"1: MOV v2.2, [v0+2].2",
		"1: MOV v3.4, [v0+4].4",
		"1: MOV v4.8, [v0+8].8",
		"1: MOV [v0+16].1, $7",
		"1: MOV [v0+18].2, v2.2",
		"1: MOV [v0+20].4, v3.4",
		"1: MOV [v0+24].8, v4.8",
		"1: MOVABS v5.8, $4294967296",
		"1: MOV [v0+32].8, v5.8",
		"1: MOV %rax.8, v4.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const float_ir[] = {
		"func $g global (i64 v1) -> f64 {",
		"b0:",
		"  v2 = load.f32 [v1+0] align 4",
		"  v3 = load.f64 [v1+8] align 8",
		"  store.f32 [v1+16], v2 align 4",
		"  store.f64 [v1+24], v3 align 8",
		"  v4 = copy.f64 v3",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const float_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOVSS v1.4, [v0+0].4",
		"1: MOVSD v2.8, [v0+8].8",
		"1: MOVSS [v0+16].4, v1.4",
		"1: MOVSD [v0+24].8, v2.8",
		"1: MOVAPS v3.16, v2.16",
		"1: MOVSD %xmm0.8, v3.8",
		"1: RET mask=4",
		NULL
	};
	static const char *const extended_ir[] = {
		"func $g global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = load.f80 [v1+0] align 16",
		"  store.f80 [v1+16], v2 align 16",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const extended_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOV v1.8, [v0+0].8",
		"1: MOV [s0+0].8, v1.8",
		"1: MOV v1.2, [v0+8].2",
		"1: MOV [s0+8].2, v1.2",
		"1: MOV v2.8, [s0+0].8",
		"1: MOV [v0+16].8, v2.8",
		"1: MOV v2.2, [s0+8].2",
		"1: MOV [v0+24].2, v2.2",
		"1: MOV %rax.4, $0",
		"1: RET mask=1",
		NULL
	};
	static const char *const folded_ir[] = {
		"object $data size 16 align 8 local zero",
		"func $h global () -> i32 {",
		"  slot s0 size 16 align 4 local",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = load.i32 [v1+4] align 4",
		"  v3 = globaladdr $data",
		"  store.i32 [v3+8], v2 align 4",
		"  v4 = slotaddr s0",
		"  v5 = load.i32 [v4+0] align 4",
		"  v6 = add.i32 v5, 1",
		"  store.i32 [v4+4], v6 align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const redefined_ir[] = {
		"func $h global () -> i32 {",
		"  slot s0 size 4 align 4 local",
		"  slot s1 size 4 align 4 local",
		"b0:",
		"  v1 = slotaddr s0",
		"  v1 = slotaddr s1",
		"  v2 = load.i32 [v1+0] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const redefined_expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: LEA v0.8, [s1+0].8",
		"1: MOV v1.4, [v0+0].4",
		"1: MOV %rax.4, v1.4",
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
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: JMP b2",
		"2: MOV v1.4, [v0+0].4",
		"2: MOV %rax.4, v1.4",
		"2: RET mask=1",
		NULL
	};
	static const char *const folded_expected[] = {
		"0: JMP b1",
		"1: MOV v1.4, [s0+4].4",
		"1: MOV [$data+8 pcrel].4, v1.4",
		"1: LEA v3.8, [s0+0].8",
		"1: MOV v4.4, [v3+0].4",
		"1: MOV v5.8, v4.8",
		"1: ADD v5.4, $1",
		"1: MOV [v3+4].4, v5.4",
		"1: MOV %rax.4, v1.4",
		"1: RET mask=1",
		NULL
	};

	static const char *const far_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = load.i32 [v1+4294967296] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const far_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOVABS v2.8, $4294967296",
		"1: ADD v2.8, v0.8",
		"1: MOV v1.4, [v2+0].4",
		"1: MOV %rax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const offsets_ir[] = {
		"object $data size 32 align 8 local zero",
		"func $k global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $data+16",
		"  v2 = load.i32 [v1+4] align 4",
		"  v3 = load.i32 [$data+8] align 4",
		"  v4 = load.i32 [$data+8+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const offsets_expected[] = {
		"0: JMP b1",
		"1: MOV v1.4, [$data+20 pcrel].4",
		"1: MOV v2.4, [$data+8 pcrel].4",
		"1: MOV v3.4, [$data+12 pcrel].4",
		"1: MOV %rax.4, v1.4",
		"1: RET mask=1",
		NULL
	};

	/* Each integer size is one move of that size; a constant that fits is part of the store. */
	expect_function("integers", integer_ir, "f", -1, integer_expected);

	/* A float and a double move with the scalar moves; a copy between XMM registers is a whole-register move. */
	expect_function("floats", float_ir, "g", -1, float_expected);

	/* A long double is moved as eight bytes and two bytes through a general register. */
	expect_function("long double", extended_ir, "g", -1, extended_expected);

	/* An offset that is not a 32-bit displacement is added to the base in a register. */
	expect_function("far offset", far_ir, "f", -1, far_expected);

	/* The offsets of a folded symbol address and of the access add up. */
	expect_function("symbol offsets", offsets_ir, "k", -1, offsets_expected);

	/* The address of a slot or of a bound symbol that is used once, by an access, is part of the access; one used twice is made once. */
	expect_function("folded addresses", folded_ir, "h", -1, folded_expected);

	/* An address that is defined twice, or used in another block than the one that makes it, is not folded. */
	expect_function("address defined twice", redefined_ir, "h", -1, redefined_expected);
	expect_function("address used in another block", other_block_ir, "h", -1, other_block_expected);
}

/* Checks lower global local vs got: a bound symbol is reached from the program counter; any other through the GOT. */
static void
test_lower_global_local_vs_got(void)
{
	static const char *const ir[] = {
		"object $local_data size 16 align 8 local zero",
		"object $hid size 8 align 8 global hidden zero",
		"declare object $ext",
		"object $prot size 8 align 8 global protected zero",
		"declare object $undef_hidden hidden",
		"declare object $undef_internal internal",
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
		"  v9 = globaladdr $undef_internal",
		"  v10 = globaladdr $undef_prot",
		"  v11 = globaladdr $undef_weak_hidden",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [$local_data+4 pcrel].8",
		"1: MOV v1.8, [$ext+0 got].8",
		"1: ADD v1.8, $8",
		"1: LEA v2.8, [$hid+0 pcrel].8",
		"1: MOV v3.4, [$local_data+0 pcrel].4",
		"1: MOV v11.8, [$ext+0 got].8",
		"1: MOV v4.4, [v11+0].4",
		"1: MOV v5.8, [$ext+0 got].8",
		"1: ADD v5.8, $16",
		"1: LEA v6.8, [$prot+0 pcrel].8",
		"1: LEA v7.8, [$undef_hidden+0 pcrel].8",
		"1: LEA v8.8, [$undef_internal+0 pcrel].8",
		"1: MOV v9.8, [$undef_prot+0 got].8",
		"1: MOV v10.8, [$undef_weak_hidden+0 got].8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};

	/* A symbol defined here (static or hidden) is one lea or one direct access; an external one is read from its GOT slot and the access goes through it. */
	expect_function("symbols", ir, "f", -1, expected);
}

/* Checks lower call direct plt: a call to a bound function is direct; any other goes through the PLT. */
static void
test_lower_call_direct_plt(void)
{
	static const char *const ir[] = {
		"declare func $ext",
		"declare func $hid_fn hidden",
		"declare func $prot_fn protected",
		"declare func $weak_hid_fn weak hidden",
		"func $loc local () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = call.i32 $ext(i32 v1)",
		"  call.void $loc()",
		"  call.void $hid_fn()",
		"  call.void $prot_fn()",
		"  call.void $weak_hid_fn()",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: MOV %rdi.4, v0.4",
		"1: CALL $ext call, {gp=1 sse=0 al=0 stack=0}",
		"1: MOV v1.4, %rax.4",
		"1: CALL $loc pcrel, {gp=0 sse=0 al=0 stack=0}",
		"1: CALL $hid_fn pcrel, {gp=0 sse=0 al=0 stack=0}",
		"1: CALL $prot_fn call, {gp=0 sse=0 al=0 stack=0}",
		"1: CALL $weak_hid_fn call, {gp=0 sse=0 al=0 stack=0}",
		"1: MOV %rax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;

	expect_function("direct and plt", ir, "f", -1, expected);

	/* A function that makes a call is marked, so that the frame keeps room for the outgoing arguments. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered)
		CHECK_U64(fx.func.has_calls, 1);

	fixture_close(&fx);
}

/* Checks lower call indirect: the callee in a register. */
static void
test_lower_call_indirect(void)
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
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: MOV %rdi.4, v1.4",
		"1: CALL v0.8, {gp=1 sse=0 al=0 stack=0}",
		"1: MOV v2.4, %rax.4",
		"1: MOV %rax.4, v2.4",
		"1: RET mask=1",
		NULL
	};

	expect_function("indirect", ir, "f", -1, expected);
}

/* Checks lower call varargs al: al holds the number of XMM registers for a variadic or unprototyped callee, and for no other. */
static void
test_lower_call_varargs_al(void)
{
	static const char *const variadic_ir[] = {
		"declare func $printf",
		"func $f global (i64 v1, f64 v2, f64 v3) -> i32 {",
		"b0:",
		"  v4 = call.i32 $printf(i64 v1, f64 v2, f64 v3) fixed 1 variadic",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const variadic_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOVSD v1.8, %xmm0.8",
		"0: MOVSD v2.8, %xmm1.8",
		"0: JMP b1",
		"1: MOV %rdi.8, v0.8",
		"1: MOVSD %xmm0.8, v1.8",
		"1: MOVSD %xmm1.8, v2.8",
		"1: MOV %rax.4, $2",
		"1: CALL $printf call, {gp=1 sse=2 al=1 stack=0}",
		"1: MOV v3.4, %rax.4",
		"1: MOV %rax.4, v3.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const unprototyped_ir[] = {
		"declare func $printf",
		"func $g global () -> void {",
		"b0:",
		"  call.void $printf() unprototyped",
		"  ret",
		"}",
		NULL
	};
	static const char *const unprototyped_expected[] = {
		"0: JMP b1",
		"1: MOV %rax.4, $0",
		"1: CALL $printf call, {gp=0 sse=0 al=1 stack=0}",
		"1: RET mask=0",
		NULL
	};

	expect_function("variadic", variadic_ir, "f", -1, variadic_expected);
	expect_function("unprototyped", unprototyped_ir, "g", -1, unprototyped_expected);
}

/* Patches the first call of the function f of a module: the extension of its arguments, from the signedness of their C types. */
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

/* Lowers a function after patching the extensions of its first call and compares it with the expected lines. */
static void
expect_call_extensions(
	const char *name,
	const char *const *ir_lines,
	const enum ir_ext *extensions,
	unsigned count,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	/* Reads the function, sets the extensions as the front end would and lowers it. */
	fixture_parse(&fx, ir_lines);
	if (fx.parsed) {
		patch_call_extensions(&fx, extensions, count);
		fixture_lower(&fx, "f");
	}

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

/* Checks lower call narrow ext: a narrow argument is widened to 32 bits by the signedness of its C type, in a register and on the stack. */
static void
test_lower_call_narrow_ext(void)
{
	static const char *const register_ir[] = {
		"declare func $g",
		"func $f global (i8 v1, i16 v2, i8 v3) -> void {",
		"b0:",
		"  call.void $g(i8 v1, i16 v2, i8 v3)",
		"  ret",
		"}",
		NULL
	};
	static const enum ir_ext register_extensions[3] = { IR_EXT_ZERO, IR_EXT_SIGN, IR_EXT_ZERO };
	static const char *const register_expected[] = {
		"0: MOV v0.1, %rdi.1",
		"0: MOV v1.2, %rsi.2",
		"0: MOV v2.1, %rdx.1",
		"0: JMP b1",
		"1: MOVZX %rdi.4, v0.1",
		"1: MOVSX %rsi.4, v1.2",
		"1: MOVZX %rdx.4, v2.1",
		"1: CALL $g call, {gp=3 sse=0 al=0 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const stack_ir[] = {
		"declare func $g",
		"func $f global () -> void {",
		"b0:",
		"  call.void $g(i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i8 -3)",
		"  ret",
		"}",
		NULL
	};
	static const enum ir_ext zero_extension[7] = { IR_EXT_NONE, IR_EXT_NONE, IR_EXT_NONE, IR_EXT_NONE, IR_EXT_NONE, IR_EXT_NONE, IR_EXT_ZERO };
	static const enum ir_ext sign_extension[7] = { IR_EXT_NONE, IR_EXT_NONE, IR_EXT_NONE, IR_EXT_NONE, IR_EXT_NONE, IR_EXT_NONE, IR_EXT_SIGN };
	static const char *const zero_expected[] = {
		"0: JMP b1",
		"1: MOV [%rsp+0].4, $253",
		"1: MOV %rdi.8, $1",
		"1: MOV %rsi.8, $2",
		"1: MOV %rdx.8, $3",
		"1: MOV %rcx.8, $4",
		"1: MOV %r8.8, $5",
		"1: MOV %r9.8, $6",
		"1: CALL $g call, {gp=6 sse=0 al=0 stack=16}",
		"1: RET mask=0",
		NULL
	};
	static const char *const sign_expected[] = {
		"0: JMP b1",
		"1: MOV [%rsp+0].4, $-3",
		"1: MOV %rdi.8, $1",
		"1: MOV %rsi.8, $2",
		"1: MOV %rdx.8, $3",
		"1: MOV %rcx.8, $4",
		"1: MOV %r8.8, $5",
		"1: MOV %r9.8, $6",
		"1: CALL $g call, {gp=6 sse=0 al=0 stack=16}",
		"1: RET mask=0",
		NULL
	};

	/* unsigned char and _Bool are zero-extended, signed short sign-extended, into the 32-bit register. */
	expect_call_extensions("registers", register_ir, register_extensions, 3, register_expected);

	/* The seventh argument is stored on the stack, widened first, before the argument registers are set. */
	expect_call_extensions("stack zero", stack_ir, zero_extension, 7, zero_expected);
	expect_call_extensions("stack sign", stack_ir, sign_extension, 7, sign_expected);
}

/* Lowers a function after setting how its narrow result is widened and compares it with the expected lines. */
static void
expect_return_extension(
	const char *name,
	const char *const *ir_lines,
	enum ir_ext extension,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	struct ir_func *function;

	/* Reads the function and sets the extension of its result as the front end would. */
	fixture_parse(&fx, ir_lines);
	if (fx.parsed) {
		function = fixture_function(&fx, "f");
		if (function != NULL)
			function->ret_ext = extension;

		fixture_lower(&fx, "f");
	}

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

/* Checks lower return narrow ext: a narrow result is widened to 32 bits by the signedness of the C type, the callee's side of the rule. */
static void
test_lower_return_narrow_ext(void)
{
	static const char *const register_ir[] = {
		"func $f global (i8 v1) -> i8 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const sign_expected[] = {
		"0: MOV v0.1, %rdi.1",
		"0: JMP b1",
		"1: MOVSX %rax.4, v0.1",
		"1: RET mask=1",
		NULL
	};
	static const char *const zero_expected[] = {
		"0: MOV v0.1, %rdi.1",
		"0: JMP b1",
		"1: MOVZX %rax.4, v0.1",
		"1: RET mask=1",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $f global () -> i16 {",
		"b0:",
		"  ret -1",
		"}",
		NULL
	};
	static const char *const constant_sign_expected[] = {
		"0: JMP b1",
		"1: MOV %rax.4, $-1",
		"1: RET mask=1",
		NULL
	};
	static const char *const constant_zero_expected[] = {
		"0: JMP b1",
		"1: MOV %rax.4, $65535",
		"1: RET mask=1",
		NULL
	};

	expect_return_extension("signed", register_ir, IR_EXT_SIGN, sign_expected);
	expect_return_extension("unsigned", register_ir, IR_EXT_ZERO, zero_expected);
	expect_return_extension("signed constant", constant_ir, IR_EXT_SIGN, constant_sign_expected);
	expect_return_extension("unsigned constant", constant_ir, IR_EXT_ZERO, constant_zero_expected);
}

/* Checks lower call struct args: an aggregate in registers is loaded by eightbyte, one in memory is copied to the outgoing area first. */
static void
test_lower_call_struct_args(void)
{
	static const char *const ir[] = {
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
	static const char *const expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: LEA v1.8, [s1+0].8",
		"1: MOV v2.8, [v1+0].8",
		"1: MOV [%rsp+0].8, v2.8",
		"1: MOV v2.8, [v1+8].8",
		"1: MOV [%rsp+8].8, v2.8",
		"1: MOV v2.8, [v1+16].8",
		"1: MOV [%rsp+16].8, v2.8",
		"1: MOV %rdi.8, [v0+0].8",
		"1: MOVSD %xmm0.8, [v0+8].8",
		"1: MOV %rsi.4, $7",
		"1: CALL $g call, {gp=2 sse=1 al=0 stack=32}",
		"1: RET mask=0",
		NULL
	};

	static const char *const overaligned_ir[] = {
		"agg A0 size 32 align 32",
		"declare func $g",
		"func $k global (i64 v1) -> void {",
		"  slot s0 size 32 align 16 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  call.void $g(i64 v1, blk A0 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const overaligned_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: LEA v1.8, [s0+0].8",
		"1: MOV v2.8, %rsp.8",
		"1: AND %rsp.8, $-32",
		"1: MOV v3.8, [v1+0].8",
		"1: MOV [%rsp+0].8, v3.8",
		"1: MOV v3.8, [v1+8].8",
		"1: MOV [%rsp+8].8, v3.8",
		"1: MOV v3.8, [v1+16].8",
		"1: MOV [%rsp+16].8, v3.8",
		"1: MOV v3.8, [v1+24].8",
		"1: MOV [%rsp+24].8, v3.8",
		"1: MOV %rdi.8, v0.8",
		"1: CALL $g call, {gp=1 sse=0 al=0 stack=32}",
		"1: MOV %rsp.8, v2.8",
		"1: RET mask=0",
		NULL
	};

	static const char *const hidden_ir[] = {
		"agg A0 size 24 align 8",
		"declare func $g",
		"func $h global (i64 v1, i32 v2) -> void {",
		"b0:",
		"  call.blk $g(i32 v2) ret A0 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const hidden_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: MOV %rdi.8, v0.8",
		"1: MOV %rsi.4, v1.4",
		"1: CALL $g call, {gp=2 sse=0 al=0 stack=0}",
		"1: RET mask=0",
		NULL
	};

	/* {long; double} travels in rdi and xmm0; the 24-byte aggregate is copied to the stack, which comes first. */
	expect_function("aggregates", ir, "f", -1, expected);

	/* rsp is rounded down to the 32 bytes of the aggregate for the call, which finds it at a multiple of 32, and is put back after it. */
	expect_function("overaligned on the stack", overaligned_ir, "k", -1, overaligned_expected);

	/* A result in memory: the address of the buffer is the first argument, in rdi, and the others move up by one register. */
	expect_function("result in memory", hidden_ir, "h", -1, hidden_expected);
}

/* Checks lower call ms overaligned: a copy passed by address keeps the alignment of the aggregate by rounding its address up in a slot with room for it. */
static void
test_lower_call_ms_overaligned(void)
{
	static const char *const register_ir[] = {
		"agg A0 size 32 align 64",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 32 align 16 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1) msabi",
		"  ret",
		"}",
		NULL
	};
	static const char *const register_expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: LEA v1.8, [s1+0].8",
		"1: ADD v1.8, $63",
		"1: AND v1.8, $-64",
		"1: MOV v2.8, [v0+0].8",
		"1: MOV [v1+0].8, v2.8",
		"1: MOV v2.8, [v0+8].8",
		"1: MOV [v1+8].8, v2.8",
		"1: MOV v2.8, [v0+16].8",
		"1: MOV [v1+16].8, v2.8",
		"1: MOV v2.8, [v0+24].8",
		"1: MOV [v1+24].8, v2.8",
		"1: LEA v3.8, [s1+0].8",
		"1: ADD v3.8, $63",
		"1: AND v3.8, $-64",
		"1: MOV %rcx.8, v3.8",
		"1: CALL $g call, {gp=1 sse=0 al=0 stack=32}",
		"1: RET mask=0",
		NULL
	};
	static const char *const stack_ir[] = {
		"agg A0 size 32 align 64",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 32 align 16 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(i64 1, i64 2, i64 3, i64 4, blk A0 v1) msabi",
		"  ret",
		"}",
		NULL
	};
	static const char *const stack_expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: LEA v1.8, [s1+0].8",
		"1: ADD v1.8, $63",
		"1: AND v1.8, $-64",
		"1: MOV v2.8, [v0+0].8",
		"1: MOV [v1+0].8, v2.8",
		"1: MOV v2.8, [v0+8].8",
		"1: MOV [v1+8].8, v2.8",
		"1: MOV v2.8, [v0+16].8",
		"1: MOV [v1+16].8, v2.8",
		"1: MOV v2.8, [v0+24].8",
		"1: MOV [v1+24].8, v2.8",
		"1: LEA v3.8, [s1+0].8",
		"1: ADD v3.8, $63",
		"1: AND v3.8, $-64",
		"1: MOV [%rsp+32].8, v3.8",
		"1: MOV %rcx.8, $1",
		"1: MOV %rdx.8, $2",
		"1: MOV %r8.8, $3",
		"1: MOV %r9.8, $4",
		"1: CALL $g call, {gp=15 sse=0 al=0 stack=48}",
		"1: RET mask=0",
		NULL
	};
	static const char *const aligned_ir[] = {
		"agg A0 size 32 align 16",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 32 align 16 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1) msabi",
		"  ret",
		"}",
		NULL
	};
	static const char *const aligned_expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: MOV v1.8, [v0+0].8",
		"1: MOV [s1+0].8, v1.8",
		"1: MOV v1.8, [v0+8].8",
		"1: MOV [s1+8].8, v1.8",
		"1: MOV v1.8, [v0+16].8",
		"1: MOV [s1+16].8, v1.8",
		"1: MOV v1.8, [v0+24].8",
		"1: MOV [s1+24].8, v1.8",
		"1: LEA %rcx.8, [s1+0].8",
		"1: CALL $g call, {gp=1 sse=0 al=0 stack=32}",
		"1: RET mask=0",
		NULL
	};
	struct fixture fx;

	/* The copy is aligned to 64, so its address is rounded up; rcx, or the first stack slot after the shadow area, gets the rounded address. */
	expect_function("overaligned address in a register", register_ir, "f", -1, register_expected);
	expect_function("overaligned address on the stack", stack_ir, "f", -1, stack_expected);

	/* A copy aligned to 16 is addressed by a plain LEA, without rounding. */
	expect_function("aligned to 16", aligned_ir, "f", -1, aligned_expected);

	/* The copy slot is the size and the alignment less 16 bytes (32 + 64 - 16), and is itself aligned to 16. */
	fixture_parse(&fx, register_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK_U64(cg_slot_count(&fx.func), 2);
		CHECK_U64(cg_slot_at(&fx.func, 1)->size, 80);
		CHECK_U64(cg_slot_at(&fx.func, 1)->align, 16);
	}

	fixture_close(&fx);

	/* A copy aligned to 16 or less has the size of the aggregate. */
	fixture_parse(&fx, aligned_ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK_U64(cg_slot_count(&fx.func), 2);
		CHECK_U64(cg_slot_at(&fx.func, 1)->size, 32);
		CHECK_U64(cg_slot_at(&fx.func, 1)->align, 16);
	}

	fixture_close(&fx);
}

/* Checks lower param struct regs: an aggregate parameter in registers is stored into its slot, which is rounded up to eight bytes. */
static void
test_lower_param_struct_regs(void)
{
	static const char *const ir[] = {
		"agg A0 size 12 align 4 leaves 0:f32 4:f32 8:f32",
		"func $f global (blk A0 s0, i64 v1) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVSD [s0+0].8, %xmm0.8",
		"0: MOVSS [s0+8].4, %xmm1.4",
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const stack_ir[] = {
		"func $f global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, f80 v8) -> void {",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const stack_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.8, %rsi.8",
		"0: MOV v2.8, %rdx.8",
		"0: MOV v3.8, %rcx.8",
		"0: MOV v4.8, %r8.8",
		"0: MOV v5.8, %r9.8",
		"0: MOV v6.8, [%rbp+16].8",
		"0: MOV v7.8, [%rbp+32].8",
		"0: MOV [s0+0].8, v7.8",
		"0: MOV v7.2, [%rbp+40].2",
		"0: MOV [s0+8].2, v7.2",
		"0: JMP b1",
		"1: RET mask=0",
		NULL
	};
	struct fixture fx;

	/* {float; float; float} comes in xmm0 and xmm1, and the stores write the 12 bytes and no more. */
	expect_function("parameter in registers", ir, "f", -1, expected);

	/* The slot is a multiple of eight bytes, so that nothing needs to know how the registers were written. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK_U64(cg_slot_count(&fx.func), 1);
		CHECK_U64(cg_slot_at(&fx.func, 0)->size, 16);
	}

	fixture_close(&fx);

	/* A seventh integer is on the stack at rbp + 16; a long double after it is 16-byte aligned, so at rbp + 32. */
	expect_function("parameters on the stack", stack_ir, "f", -1, stack_expected);
}

/* Checks lower overaligned slot: a slot aligned to more than 16 has room to round its address up, and every use rounds it. */
static void
test_lower_overaligned_slot(void)
{
	static const char *const ir[] = {
		"agg A0 size 8 align 32 leaves 0:i64",
		"func $f global (blk A0 s0) -> i32 {",
		"  slot s0 size 8 align 32 taken",
		"  slot s1 size 64 align 64 taken",
		"b0:",
		"  v1 = slotaddr s1",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: LEA v2.8, [s0+0].8",
		"0: ADD v2.8, $31",
		"0: AND v2.8, $-32",
		"0: MOV [v2+0].8, %rdi.8",
		"0: JMP b1",
		"1: LEA v0.8, [s1+0].8",
		"1: ADD v0.8, $63",
		"1: AND v0.8, $-64",
		"1: MOV v1.4, [v0+4].4",
		"1: MOV %rax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const stack_ir[] = {
		"agg A0 size 32 align 32",
		"func $f global (blk A0 s0) -> void {",
		"  slot s0 size 32 align 32 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const stack_expected[] = {
		"0: LEA v0.8, [s0+0].8",
		"0: ADD v0.8, $31",
		"0: AND v0.8, $-32",
		"0: MOV v1.8, [%rbp+16].8",
		"0: MOV [v0+0].8, v1.8",
		"0: MOV v1.8, [%rbp+24].8",
		"0: MOV [v0+8].8, v1.8",
		"0: MOV v1.8, [%rbp+32].8",
		"0: MOV [v0+16].8, v1.8",
		"0: MOV v1.8, [%rbp+40].8",
		"0: MOV [v0+24].8, v1.8",
		"0: JMP b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const ms_ir[] = {
		"agg A0 size 32 align 32",
		"agg A1 size 8 align 64 leaves 0:i64",
		"func $f global msabi (blk A0 s0, blk A1 s1, i64 v1, i64 v2, blk A0 s2, blk A1 s3) -> void {",
		"  slot s0 size 32 align 32 taken",
		"  slot s1 size 8 align 64 taken",
		"  slot s2 size 32 align 32 taken",
		"  slot s3 size 8 align 64 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const ms_expected[] = {
		"0: MOV v2.8, %rcx.8",
		"0: LEA v3.8, [s1+0].8",
		"0: ADD v3.8, $63",
		"0: AND v3.8, $-64",
		"0: MOV [v3+0].8, %rdx.8",
		"0: MOV v0.8, %r8.8",
		"0: MOV v1.8, %r9.8",
		"0: LEA v4.8, [s0+0].8",
		"0: ADD v4.8, $31",
		"0: AND v4.8, $-32",
		"0: MOV v5.8, [v2+0].8",
		"0: MOV [v4+0].8, v5.8",
		"0: MOV v5.8, [v2+8].8",
		"0: MOV [v4+8].8, v5.8",
		"0: MOV v5.8, [v2+16].8",
		"0: MOV [v4+16].8, v5.8",
		"0: MOV v5.8, [v2+24].8",
		"0: MOV [v4+24].8, v5.8",
		"0: MOV v6.8, [%rbp+48].8",
		"0: LEA v7.8, [s2+0].8",
		"0: ADD v7.8, $31",
		"0: AND v7.8, $-32",
		"0: MOV v8.8, [v6+0].8",
		"0: MOV [v7+0].8, v8.8",
		"0: MOV v8.8, [v6+8].8",
		"0: MOV [v7+8].8, v8.8",
		"0: MOV v8.8, [v6+16].8",
		"0: MOV [v7+16].8, v8.8",
		"0: MOV v8.8, [v6+24].8",
		"0: MOV [v7+24].8, v8.8",
		"0: LEA v9.8, [s3+0].8",
		"0: ADD v9.8, $63",
		"0: AND v9.8, $-64",
		"0: MOV v10.8, [%rbp+56].8",
		"0: MOV [v9+0].8, v10.8",
		"0: JMP b1",
		"1: RET mask=0",
		NULL
	};
	struct fixture fx;

	/* The parameter is rebuilt and the slot read at rounded addresses, never at a constant offset from rbp. */
	expect_function("over-aligned slots", ir, "f", -1, expected);

	/* An aggregate in memory on the caller's stack is copied to the rounded address of its slot. */
	expect_function("over-aligned parameter on the stack", stack_ir, "f", -1, stack_expected);

	/*
	 * In the Microsoft convention, an aggregate of 8 bytes in a register or on the stack, and one passed by
	 * address in a register or on the stack, are each copied to the rounded address of its slot.  No C type has
	 * 8 bytes aligned to 64, but such an aggregate takes the paths of those of 8 bytes.
	 */
	expect_function("over-aligned parameters of the Microsoft convention", ms_ir, "f", -1, ms_expected);

	/* Each slot keeps the frame's alignment and grows by its alignment less 16. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK_U64(cg_slot_at(&fx.func, 0)->size, 24);
		CHECK_U64(cg_slot_at(&fx.func, 0)->align, 16);
		CHECK_U64(cg_slot_at(&fx.func, 1)->size, 112);
		CHECK_U64(cg_slot_at(&fx.func, 1)->align, 16);
	}

	fixture_close(&fx);
}

/* Checks lower return struct memory: a result in memory is copied to the caller's buffer and its address returned in rax. */
static void
test_lower_return_struct_memory(void)
{
	static const char *const ir[] = {
		"agg A0 size 24 align 8",
		"func $f global (i64 v1) -> blk A0 {",
		"  slot s0 size 24 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v2.8, %rdi.8",
		"0: MOV v0.8, %rsi.8",
		"0: JMP b1",
		"1: LEA v1.8, [s0+0].8",
		"1: MOV v3.8, [v1+0].8",
		"1: MOV [v2+0].8, v3.8",
		"1: MOV v3.8, [v1+8].8",
		"1: MOV [v2+8].8, v3.8",
		"1: MOV v3.8, [v1+16].8",
		"1: MOV [v2+16].8, v3.8",
		"1: MOV %rax.8, v2.8",
		"1: RET mask=1",
		NULL
	};

	/* rdi is the hidden pointer, so the first parameter is in rsi. */
	expect_function("hidden pointer", ir, "f", -1, expected);
}

/* Checks lower return struct regs: the eightbytes go to rax, rdx, xmm0 and xmm1 by their class, without reading past the aggregate. */
static void
test_lower_return_struct_regs(void)
{
	static const char *const mixed_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:f64",
		"func $f global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const mixed_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOV %rax.8, [v0+0].8",
		"1: MOVSD %xmm0.8, [v0+8].8",
		"1: RET mask=5",
		NULL
	};
	static const char *const floats_ir[] = {
		"agg A0 size 12 align 4 leaves 0:f32 4:f32 8:f32",
		"func $f global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const floats_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOVSD %xmm0.8, [v0+0].8",
		"1: MOVSS %xmm1.4, [v0+8].4",
		"1: RET mask=12",
		NULL
	};
	static const char *const odd_ir[] = {
		"agg A0 size 7 align 4 leaves 0:i32 4:i16 6:i8",
		"func $f global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const odd_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOV %rax.4, [v0+0].4",
		"1: MOVZX v1.4, [v0+4].2",
		"1: SHL v1.8, $32",
		"1: OR %rax.8, v1.8",
		"1: MOVZX v2.4, [v0+6].1",
		"1: SHL v2.8, $48",
		"1: OR %rax.8, v2.8",
		"1: RET mask=1",
		NULL
	};

	static const char *const pair_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"func $f global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const pair_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOV %rax.8, [v0+0].8",
		"1: MOV %rdx.8, [v0+8].8",
		"1: RET mask=3",
		NULL
	};

	/* {long; double} comes back in rax and xmm0. */
	expect_function("integer and double", mixed_ir, "f", -1, mixed_expected);

	/* Three floats are an 8-byte and a 4-byte eightbyte in xmm0 and xmm1. */
	expect_function("three floats", floats_ir, "f", -1, floats_expected);

	/* {long; long} comes back in rax and rdx. */
	expect_function("two integers", pair_ir, "f", -1, pair_expected);

	/* Seven bytes are loaded as 4, 2 and 1 bytes and combined. */
	expect_function("seven bytes", odd_ir, "f", -1, odd_expected);
}

/* Checks lower return struct long double: a struct of one long double comes back in st(0), and the caller stores it. */
static void
test_lower_return_struct_long_double(void)
{
	static const char *const callee_ir[] = {
		"agg A0 size 16 align 16 leaves 0:f80",
		"func $f global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const callee_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: FLD [v0+0].10",
		"1: RET mask=0",
		NULL
	};
	static const char *const caller_ir[] = {
		"agg A0 size 16 align 16 leaves 0:f80",
		"declare func $g",
		"func $h global (i64 v1) -> void {",
		"b0:",
		"  call.blk $g() ret A0 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const caller_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: CALL $g call, {gp=0 sse=0 al=0 stack=0}",
		"1: FSTP [v0+0].10",
		"1: RET mask=0",
		NULL
	};

	expect_function("callee", callee_ir, "f", -1, callee_expected);
	expect_function("caller", caller_ir, "h", -1, caller_expected);
}

/* Checks lower call unused f80 result: a long double the call leaves on the x87 stack is popped when nobody uses it. */
static void
test_lower_call_unused_f80_result(void)
{
	static const char *const unused_ir[] = {
		"declare func $g",
		"func $f global () -> void {",
		"b0:",
		"  v1 = call.f80 $g()",
		"  ret",
		"}",
		NULL
	};
	static const char *const unused_expected[] = {
		"0: JMP b1",
		"1: CALL $g call, {gp=0 sse=0 al=0 stack=0}",
		"1: FPOP",
		"1: RET mask=0",
		NULL
	};
	static const char *const used_ir[] = {
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 16 align 16 local",
		"b0:",
		"  v1 = call.f80 $g()",
		"  v2 = slotaddr s0",
		"  store.f80 [v2+0], v1 align 16",
		"  ret",
		"}",
		NULL
	};
	static const char *const used_expected[] = {
		"0: JMP b1",
		"1: CALL $g call, {gp=0 sse=0 al=0 stack=0}",
		"1: FSTP [s1+0].10",
		"1: MOV v1.8, [s1+0].8",
		"1: MOV [s0+0].8, v1.8",
		"1: MOV v1.2, [s1+8].2",
		"1: MOV [s0+8].2, v1.2",
		"1: RET mask=0",
		NULL
	};

	expect_function("unused", unused_ir, "f", -1, unused_expected);
	expect_function("used", used_ir, "f", -1, used_expected);
}

/* Checks lower varargs entry no branch: the registers are saved without looking at al, all before the first jump. */
static void
test_lower_varargs_entry_no_branch(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, ...) -> i32 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: MOV %rax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;
	const struct cg_block *entry;
	const struct cg_inst *last;
	uint32_t number;
	unsigned jumps;

	/* The six general registers, then the eight XMM registers, then the named parameter. */
	expect_function("save area", ir, "f", 0, expected);

	/* The entry block has no conditional jump and ends with the jump to the first IR block, after every save and every parameter copy. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		entry = cg_block_at(&fx.func, 0);
		jumps = 0;
		for (number = 0;
		     number < cg_inst_count(entry);
		     number++) {
			if (cg_inst_at(entry, number)->opcode == X64_JCC)
				jumps++;
		}

		CHECK_U64(jumps, 0);
		last = cg_inst_at(entry, cg_inst_count(entry) - 1);
		CHECK_U64(last->opcode, X64_JMP);
		CHECK_U64(cg_inst_count(entry), 6 + 8 + 1 + 1);
		CHECK_U64(cg_block_count(&fx.func), 2);
		CHECK_U64(cg_slot_at(&fx.func, 0)->size, 176);
		CHECK_U64(cg_slot_at(&fx.func, 0)->align, 16);
	}

	fixture_close(&fx);
}

/* Checks lower switch table: close case values become a table in a block of its own, after a range check. */
static void
test_lower_switch_table(void)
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
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: ZEXT32 v1.4, v0.4",
		"1: SUB v1.4, $1",
		"1: CMP v1.4, $4",
		"1: JCC A, b5",
		"1: JMP b6",
		"2: MOV %rax.4, $10",
		"2: RET mask=1",
		"3: MOV %rax.4, $20",
		"3: RET mask=1",
		"4: MOV %rax.4, $30",
		"4: RET mask=1",
		"5: MOV %rax.4, $0",
		"5: RET mask=1",
		"6: JMP_TABLE v1.8, $0",
		"6: JT_TARGET b2",
		"6: JT_TARGET b3",
		"6: JT_TARGET b4",
		"6: JT_TARGET b5",
		"6: JT_TARGET b2",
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
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOV v1.8, v0.8",
		"1: MOVABS v2.8, $4294967296",
		"1: SUB v1.8, v2.8",
		"1: CMP v1.8, $3",
		"1: JCC A, b3",
		"1: JMP b4",
		"2: MOV %rax.4, $1",
		"2: RET mask=1",
		"3: MOV %rax.4, $2",
		"3: RET mask=1",
		"4: JMP_TABLE v1.8, $0",
		"4: JT_TARGET b2",
		"4: JT_TARGET b2",
		"4: JT_TARGET b2",
		"4: JT_TARGET b3",
		NULL
	};

	/* The table has an entry for every value from the first case to the last, and the holes go to the default. */
	expect_function("table", ir, "f", -1, expected);

	/* A 64-bit value is indexed in 64 bits, and a first case that is not a 32-bit immediate is subtracted from a register. */
	expect_function("64-bit table", wide_ir, "f", -1, wide_expected);
}

/* Lowers a switch of four cases with the given values and counts the jump tables it makes. */
static void
count_jump_tables(
	const char *name,
	unsigned first,
	unsigned second,
	unsigned third,
	unsigned fourth,
	unsigned expected)
{
	struct fixture fx;
	char switch_text[160];
	const char *lines[9];
	unsigned tables;
	const struct cg_block *block;
	uint32_t block_number;
	uint32_t inst_number;

	/* A function that switches on its parameter among four cases that all go to one block. */
	sprintf(switch_text, "  switch.i32 v1 [%u: b1, %u: b1, %u: b1, %u: b1] default b2", first, second, third, fourth);
	lines[0] = "func $f global (i32 v1) -> i32 {";
	lines[1] = "b0:";
	lines[2] = switch_text;
	lines[3] = "b1:";
	lines[4] = "  ret 1";
	lines[5] = "b2:";
	lines[6] = "  ret 2";
	lines[7] = "}";
	lines[8] = NULL;
	fixture_parse(&fx, lines);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		tables = 0;
		for (block_number = 0;
		     block_number < cg_block_count(&fx.func);
		     block_number++) {
			block = cg_block_at(&fx.func, block_number);
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				if (cg_inst_at(block, inst_number)->opcode == X64_JMP_TABLE)
					tables++;
			}
		}

		if (tables != expected)
			printf("  in case %s: %u tables\n", name, tables);

		CHECK_U64(tables, expected);
	}

	fixture_close(&fx);
}

/* Checks lower switch chain: a few cases, or ones far apart, are compared one by one, at the width of the value. */
static void
test_lower_switch_chain(void)
{
	static const char *const ir[] = {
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
	static const char *const expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: CMP v0.4, $0",
		"1: JCC E, b2",
		"1: JMP b5",
		"2: MOV %rax.4, $1",
		"2: RET mask=1",
		"3: MOV %rax.4, $2",
		"3: RET mask=1",
		"4: MOV %rax.4, $3",
		"4: RET mask=1",
		"5: CMP v0.4, $-1",
		"5: JCC E, b3",
		"5: JMP b4",
		NULL
	};
	static const char *const sparse_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [1: b1, 100: b1, 1000: b1, 10000: b1] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const sparse_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: CMP v0.4, $1",
		"1: JCC E, b2",
		"1: JMP b4",
		"2: MOV %rax.4, $1",
		"2: RET mask=1",
		"3: MOV %rax.4, $2",
		"3: RET mask=1",
		"4: CMP v0.4, $100",
		"4: JCC E, b2",
		"4: JMP b5",
		"5: CMP v0.4, $1000",
		"5: JCC E, b2",
		"5: JMP b6",
		"6: CMP v0.4, $10000",
		"6: JCC E, b2",
		"6: JMP b3",
		NULL
	};
	static const char *const empty_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [] default b1",
		"b1:",
		"  ret 1",
		"}",
		NULL
	};
	static const char *const empty_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: JMP b2",
		"2: MOV %rax.4, $1",
		"2: RET mask=1",
		NULL
	};

	static const char *const three_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [1: b1, 2: b1, 3: b1] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const three_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: CMP v0.4, $1",
		"1: JCC E, b2",
		"1: JMP b4",
		"2: MOV %rax.4, $1",
		"2: RET mask=1",
		"3: MOV %rax.4, $2",
		"3: RET mask=1",
		"4: CMP v0.4, $2",
		"4: JCC E, b2",
		"4: JMP b5",
		"5: CMP v0.4, $3",
		"5: JCC E, b2",
		"5: JMP b3",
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
		"0: JMP b1",
		"1: JMP b3",
		"2: MOV %rax.4, $1",
		"2: RET mask=1",
		"3: MOV %rax.4, $2",
		"3: RET mask=1",
		"4: MOV %rax.4, $3",
		"4: RET mask=1",
		NULL
	};

	/* Three cases are not enough for a table. */
	expect_function("three cases", three_ir, "f", -1, three_expected);

	/* A switch on a constant goes to the block of its case. */
	expect_function("constant value", constant_ir, "f", -1, constant_expected);

	/* Four cases with a span of 12 (three times the number of cases) make a table; a span of 13 does not. */
	count_jump_tables("dense", 0, 1, 2, 3, 1);
	count_jump_tables("span 12", 1, 5, 9, 12, 1);
	count_jump_tables("span 13", 0, 4, 8, 12, 0);

	/* The case -1 of an int is the zero-extended value 0xffffffff, compared in 32 bits as $-1. */
	expect_function("two cases", ir, "f", -1, expected);
	expect_function("sparse", sparse_ir, "f", -1, sparse_expected);
	expect_function("no cases", empty_ir, "f", -1, empty_expected);
}

/* Lowers a copy of size bytes and counts its calls and its moves. */
static void
count_block_instructions(
	const char *name,
	const char *format,
	unsigned size,
	unsigned expected_calls,
	unsigned expected_moves)
{
	struct fixture fx;
	char size_text[64];
	const char *lines[6];
	unsigned calls;
	unsigned moves;
	const struct cg_block *block;
	uint32_t block_number;
	uint32_t inst_number;

	/* A function that copies size bytes between its two parameters. */
	sprintf(size_text, format, size);
	lines[0] = "func $f global (i64 v1, i64 v2) -> void {";
	lines[1] = "b0:";
	lines[2] = size_text;
	lines[3] = "  ret";
	lines[4] = "}";
	lines[5] = NULL;

	fixture_parse(&fx, lines);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		calls = 0;
		moves = 0;
		for (block_number = 0;
		     block_number < cg_block_count(&fx.func);
		     block_number++) {
			block = cg_block_at(&fx.func, block_number);
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				if (cg_inst_at(block, inst_number)->opcode == X64_CALL)
					calls++;

				/* The entry copies two parameters; the body's moves are the rest. */
				if (block_number == 1 && cg_inst_at(block, inst_number)->opcode == X64_MOV)
					moves++;
			}
		}

		if (calls != expected_calls || (expected_calls == 0 && moves != expected_moves))
			printf("  in case %s: %u calls, %u moves\n", name, calls, moves);

		CHECK_U64(calls, expected_calls);
		if (expected_calls == 0)
			CHECK_U64(moves, expected_moves);
	}

	fixture_close(&fx);
}

/* Checks lower memcpy inline and call: a small copy is moves, a large one a call to the library, and fills likewise. */
static void
test_lower_memcpy_inline_and_call(void)
{
	static const char *const copy_ir[] = {
		"func $f global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 13 align 1",
		"  memcpy [v1], [v2] size 200 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const copy_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.8, %rsi.8",
		"0: JMP b1",
		"1: MOV v2.8, [v1+0].8",
		"1: MOV [v0+0].8, v2.8",
		"1: MOV v2.4, [v1+8].4",
		"1: MOV [v0+8].4, v2.4",
		"1: MOV v2.1, [v1+12].1",
		"1: MOV [v0+12].1, v2.1",
		"1: MOV %rdi.8, v0.8",
		"1: MOV %rsi.8, v1.8",
		"1: MOV %rdx.8, $200",
		"1: CALL $memcpy call, {gp=3 sse=0 al=0 stack=0}",
		"1: RET mask=0",
		NULL
	};
	static const char *const fill_ir[] = {
		"func $f global (i64 v1, i32 v2) -> void {",
		"b0:",
		"  memset [v1], 1 size 5 align 1",
		"  memset [v1], v2 size 8 align 8",
		"  memset [v1], 0 size 256 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const fill_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: MOVABS v2.8, $72340172838076673",
		"1: MOV [v0+0].4, v2.4",
		"1: MOV [v0+4].1, v2.1",
		"1: MOVZX v3.4, v1.1",
		"1: MOVABS v4.8, $72340172838076673",
		"1: IMUL2 v3.8, v4.8",
		"1: MOV [v0+0].8, v3.8",
		"1: MOV %rdi.8, v0.8",
		"1: MOV %rsi.8, $0",
		"1: MOV %rdx.8, $256",
		"1: CALL $memset call, {gp=3 sse=0 al=0 stack=0}",
		"1: RET mask=0",
		NULL
	};

	static const char *const byte_ir[] = {
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  memset [v1], 257 size 8 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const byte_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOVABS v1.8, $72340172838076673",
		"1: MOV [v0+0].8, v1.8",
		"1: RET mask=0",
		NULL
	};

	/* 13 bytes are 8, 4 and 1; 200 bytes are the call. */
	expect_function("copy", copy_ir, "f", -1, copy_expected);

	/* A constant byte is repeated at compile time, a byte in a register by a multiplication; a large fill is the call. */
	expect_function("fill", fill_ir, "f", -1, fill_expected);

	/* The largest inline copy is 128 bytes (sixteen moves of eight bytes in and out); 129 bytes is the call. */
	count_block_instructions("copy of 128 bytes", "  memcpy [v1], [v2] size %u align 8", 128, 0, 32);
	count_block_instructions("copy of 129 bytes", "  memcpy [v1], [v2] size %u align 8", 129, 1, 0);

	/* The same for a fill: sixteen stores of eight bytes, or the call. */
	count_block_instructions("fill of 128 bytes", "  memset [v1], 1 size %u align 8", 128, 0, 16);
	count_block_instructions("fill of 129 bytes", "  memset [v1], 1 size %u align 8", 129, 1, 0);

	/* Only the low byte of the fill value counts. */
	expect_function("fill byte", byte_ir, "f", -1, byte_expected);
}

/* Checks lower alloca: the size rounded up to 16, subtracted from rsp, and the frame pointer required. */
static void
test_lower_alloca(void)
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
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOV v3.8, v0.8",
		"1: ADD v3.8, $15",
		"1: AND v3.8, $-16",
		"1: SUB %rsp.8, v3.8",
		"1: ALLOCA_ADDR v1.8",
		"1: MOV v4.8, $40",
		"1: ADD v4.8, $15",
		"1: AND v4.8, $-16",
		"1: SUB %rsp.8, v4.8",
		"1: ALLOCA_ADDR v2.8",
		"1: MOV %rax.8, v1.8",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;

	expect_function("alloca", ir, "f", -1, expected);

	/* The stack pointer moves, so the slots must be reached from the frame pointer. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered)
		CHECK_U64(fx.func.needs_frame_pointer, 1);

	fixture_close(&fx);
}

/* Checks that a variadic function lowered with no floating-point register allowed saves none of them, and starts va_start with the registers used up. */
static void
test_lower_vastart_general_regs_only(void)
{
	static const char *const variadic_ir[] = {
		"func $f global (i32 v1, ...) -> i32 {",
		"  slot s0 size 24 align 8 taken \"ap\"",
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
	fixture_parse(&fx, variadic_ir);
	if (fx.parsed) {
		fx.module.features |= ZC_FEAT_GENERAL_REGS_ONLY;
		fixture_lower(&fx, "f");
	}
	if (fx.lowered) {
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.func);
		zc_buf_putc(&actual, 0);
		text = (const char *)actual.data;

		/* The six general registers are saved, no XMM register is, and the first floating-point offset is the end of the save area. */
		CHECK(strstr(text, "MOV [s1+40].8, %r9.8") != NULL);
		CHECK(strstr(text, "MOVAPS") == NULL);
		CHECK(strstr(text, "[v1+4].4, $176") != NULL);
		zc_buf_free(&actual);
	}
	fixture_close(&fx);
}

/* Checks lower vastart vaarg int: va_start fills the four fields; va_arg takes from the registers or the stack, joining after. */
static void
test_lower_vastart_vaarg_int(void)
{
	static const char *const integer_ir[] = {
		"func $f global (i32 v1, ...) -> i32 {",
		"  slot s0 size 24 align 8 taken \"ap\"",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.i32 [v2]",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const integer_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: LEA v1.8, [s0+0].8",
		"1: MOV [v1+0].4, $8",
		"1: MOV [v1+4].4, $48",
		"1: LEA v3.8, [%rbp+16].8",
		"1: MOV [v1+8].8, v3.8",
		"1: LEA v4.8, [s1+0].8",
		"1: MOV [v1+16].8, v4.8",
		"1: MOV v5.4, [v1+0].4",
		"1: CMP v5.4, $40",
		"1: JCC A, b2",
		"1: JMP b3",
		"2: MOV v8.8, [v1+8].8",
		"2: MOV v2.4, [v8+0].4",
		"2: ADD v8.8, $8",
		"2: MOV [v1+8].8, v8.8",
		"2: JMP b4",
		"3: MOV v6.8, [v1+16].8",
		"3: MOV v7.4, [v1+0].4",
		"3: ADD v7.8, v6.8",
		"3: MOV v2.4, [v7+0].4",
		"3: ADD [v1+0].4, $8",
		"3: JMP b4",
		"4: MOV %rax.4, v2.4",
		"4: RET mask=1",
		NULL
	};
	static const char *const double_ir[] = {
		"func $f global (...) -> f64 {",
		"  slot s0 size 24 align 8 taken \"ap\"",
		"b0:",
		"  v1 = slotaddr s0",
		"  vastart [v1]",
		"  v2 = vaarg.f64 [v1]",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: MOV [v0+0].4, $0",
		"1: MOV [v0+4].4, $48",
		"1: LEA v2.8, [%rbp+16].8",
		"1: MOV [v0+8].8, v2.8",
		"1: LEA v3.8, [s1+0].8",
		"1: MOV [v0+16].8, v3.8",
		"1: MOV v4.4, [v0+4].4",
		"1: CMP v4.4, $160",
		"1: JCC A, b2",
		"1: JMP b3",
		"2: MOV v7.8, [v0+8].8",
		"2: MOVSD v1.8, [v7+0].8",
		"2: ADD v7.8, $8",
		"2: MOV [v0+8].8, v7.8",
		"2: JMP b4",
		"3: MOV v5.8, [v0+16].8",
		"3: MOV v6.4, [v0+4].4",
		"3: ADD v6.8, v5.8",
		"3: MOVSD v1.8, [v6+0].8",
		"3: ADD [v0+4].4, $16",
		"3: JMP b4",
		"4: MOVSD %xmm0.8, v1.8",
		"4: RET mask=4",
		NULL
	};
	static const char *const copy_ir[] = {
		"func $h global (...) -> void {",
		"  slot s0 size 24 align 8 taken",
		"  slot s1 size 24 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  vacopy [v2], [v1]",
		"  vaend [v1]",
		"  vaend [v2]",
		"  unreachable",
		"}",
		NULL
	};
	static const char *const copy_expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: LEA v1.8, [s1+0].8",
		"1: MOV v2.8, [v0+0].8",
		"1: MOV [v1+0].8, v2.8",
		"1: MOV v2.8, [v0+8].8",
		"1: MOV [v1+8].8, v2.8",
		"1: MOV v2.8, [v0+16].8",
		"1: MOV [v1+16].8, v2.8",
		"1: JMP b1",
		NULL
	};

	static const char *const aggregate_ir[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i64",
		"func $f global (...) -> void {",
		"  slot s0 size 24 align 8 taken",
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
	static const char *const aggregate_expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: LEA v1.8, [s1+0].8",
		"1: MOV [v0+0].4, $0",
		"1: MOV [v0+4].4, $48",
		"1: LEA v2.8, [%rbp+16].8",
		"1: MOV [v0+8].8, v2.8",
		"1: LEA v3.8, [s2+0].8",
		"1: MOV [v0+16].8, v3.8",
		"1: MOV v4.4, [v0+0].4",
		"1: CMP v4.4, $32",
		"1: JCC A, b2",
		"1: JMP b3",
		"2: MOV v9.8, [v0+8].8",
		"2: MOV v10.8, [v9+0].8",
		"2: MOV [v1+0].8, v10.8",
		"2: MOV v10.8, [v9+8].8",
		"2: MOV [v1+8].8, v10.8",
		"2: ADD v9.8, $16",
		"2: MOV [v0+8].8, v9.8",
		"2: JMP b4",
		"3: MOV v5.8, [v0+16].8",
		"3: MOV v6.4, [v0+0].4",
		"3: ADD v6.8, v5.8",
		"3: MOV v7.8, [v6+0].8",
		"3: MOV [v1+0].8, v7.8",
		"3: MOV v8.8, [v6+8].8",
		"3: MOV [v1+8].8, v8.8",
		"3: ADD [v0+0].4, $16",
		"3: JMP b4",
		"4: RET mask=0",
		NULL
	};

	static const char *const overaligned_ir[] = {
		"agg A0 size 32 align 32",
		"func $f global (...) -> void {",
		"  slot s0 size 24 align 8 taken",
		"  slot s1 size 32 align 16 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  vastart [v1]",
		"  vaarg.blk A0 [v1], [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char *const overaligned_expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: LEA v1.8, [s1+0].8",
		"1: MOV [v0+0].4, $0",
		"1: MOV [v0+4].4, $48",
		"1: LEA v2.8, [%rbp+16].8",
		"1: MOV [v0+8].8, v2.8",
		"1: LEA v3.8, [s2+0].8",
		"1: MOV [v0+16].8, v3.8",
		"1: MOV v4.8, [v0+8].8",
		"1: ADD v4.8, $31",
		"1: AND v4.8, $-32",
		"1: MOV v5.8, [v4+0].8",
		"1: MOV [v1+0].8, v5.8",
		"1: MOV v5.8, [v4+8].8",
		"1: MOV [v1+8].8, v5.8",
		"1: MOV v5.8, [v4+16].8",
		"1: MOV [v1+16].8, v5.8",
		"1: MOV v5.8, [v4+24].8",
		"1: MOV [v1+24].8, v5.8",
		"1: ADD v4.8, $32",
		"1: MOV [v0+8].8, v4.8",
		"1: RET mask=0",
		NULL
	};

	static const char *const named_ir[] = {
		"func $f global (i32 v1, f64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, ...) -> void {",
		"  slot s0 size 24 align 8 taken",
		"b0:",
		"  v9 = slotaddr s0",
		"  vastart [v9]",
		"  ret",
		"}",
		NULL
	};
	static const char *const named_expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: MOVSD v1.8, %xmm0.8",
		"0: MOV v2.8, %rsi.8",
		"0: MOV v3.8, %rdx.8",
		"0: MOV v4.8, %rcx.8",
		"0: MOV v5.8, %r8.8",
		"0: MOV v6.8, %r9.8",
		"0: MOV v7.8, [%rbp+16].8",
		"0: JMP b1",
		"1: LEA v8.8, [s0+0].8",
		"1: MOV [v8+0].4, $48",
		"1: MOV [v8+4].4, $64",
		"1: LEA v9.8, [%rbp+24].8",
		"1: MOV [v8+8].8, v9.8",
		"1: LEA v10.8, [s1+0].8",
		"1: MOV [v8+16].8, v10.8",
		"1: RET mask=0",
		NULL
	};
	static const char *const pair_ir[] = {
		"agg A0 size 16 align 8 leaves 0:f64 8:f64",
		"func $f global (...) -> void {",
		"  slot s0 size 24 align 8 taken",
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
	static const char *const pair_expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: LEA v1.8, [s1+0].8",
		"1: MOV [v0+0].4, $0",
		"1: MOV [v0+4].4, $48",
		"1: LEA v2.8, [%rbp+16].8",
		"1: MOV [v0+8].8, v2.8",
		"1: LEA v3.8, [s2+0].8",
		"1: MOV [v0+16].8, v3.8",
		"1: MOV v4.4, [v0+4].4",
		"1: CMP v4.4, $144",
		"1: JCC A, b2",
		"1: JMP b3",
		"2: MOV v9.8, [v0+8].8",
		"2: MOV v10.8, [v9+0].8",
		"2: MOV [v1+0].8, v10.8",
		"2: MOV v10.8, [v9+8].8",
		"2: MOV [v1+8].8, v10.8",
		"2: ADD v9.8, $16",
		"2: MOV [v0+8].8, v9.8",
		"2: JMP b4",
		"3: MOV v5.8, [v0+16].8",
		"3: MOV v6.4, [v0+4].4",
		"3: ADD v6.8, v5.8",
		"3: MOV v7.8, [v6+0].8",
		"3: MOV [v1+0].8, v7.8",
		"3: MOV v8.8, [v6+16].8",
		"3: MOV [v1+8].8, v8.8",
		"3: ADD [v0+4].4, $32",
		"3: JMP b4",
		"4: RET mask=0",
		NULL
	};
	static const char *const extended_ir[] = {
		"func $f global (...) -> i32 {",
		"  slot s0 size 24 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  vastart [v1]",
		"  v2 = vaarg.f80 [v1]",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const extended_expected[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: MOV [v0+0].4, $0",
		"1: MOV [v0+4].4, $48",
		"1: LEA v1.8, [%rbp+16].8",
		"1: MOV [v0+8].8, v1.8",
		"1: LEA v2.8, [s2+0].8",
		"1: MOV [v0+16].8, v2.8",
		"1: MOV v3.8, [v0+8].8",
		"1: ADD v3.8, $15",
		"1: AND v3.8, $-16",
		"1: MOV v4.8, [v3+0].8",
		"1: MOV [s1+0].8, v4.8",
		"1: MOV v4.2, [v3+8].2",
		"1: MOV [s1+8].2, v4.2",
		"1: ADD v3.8, $16",
		"1: MOV [v0+8].8, v3.8",
		"1: MOV %rax.4, $0",
		"1: RET mask=1",
		NULL
	};

	/* The first unnamed argument is at offset 8 (one named register) and 48 (no named XMM register); the overflow area starts at rbp + 16. */
	expect_function("int", integer_ir, "f", 1, integer_expected);

	/* A double comes from the XMM part of the save area, 16 bytes a register. */
	expect_function("double", double_ir, "f", 1, double_expected);

	/* va_copy is a 24-byte copy, va_end nothing, and an unreachable block is a jump to itself. */
	expect_function("copy", copy_ir, "h", 2, copy_expected);

	/* Named parameters move the offsets past the registers they use and the overflow area past the stack arguments they use. */
	expect_function("named parameters", named_ir, "f", 1, named_expected);

	/* Two SSE registers: the offset may be at most 144, and the second eightbyte is 16 bytes on. */
	expect_function("two doubles", pair_ir, "f", 2, pair_expected);

	/* A long double is always on the stack, 16-byte aligned. */
	expect_function("long double", extended_ir, "f", 2, extended_expected);

	/* A two-register aggregate needs both of its registers free (offset at most 32) and is copied eightbyte by eightbyte from either place. */
	expect_function("aggregate", aggregate_ir, "f", 2, aggregate_expected);

	/* An aggregate aligned to 32 is in memory, at the next multiple of 32 of the overflow area, where the caller put it. */
	expect_function("overaligned aggregate", overaligned_ir, "f", 2, overaligned_expected);
}

/* What the instruction table says about one opcode, from the operand forms of the target's description. */
struct info_row {
	unsigned opcode;
	unsigned flags0;
	unsigned flags1;
	unsigned flags2;
	cg_reg fixed0;
	cg_reg fixed1;
	cg_reg fixed2;
	int terminator;
	int copy;
};

/* The rows: one per opcode except the call, the return and the thread-local call, which are checked separately. */
static const struct info_row info_rows[] = {
	{ X64_MOV, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 1 },
	{ X64_MOVABS, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_MOVSX, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_MOVZX, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_ZEXT32, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_ZERO, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_LEA, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_ADD, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_SUB, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_AND, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_OR, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_XOR, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_CMP, CG_USE, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_TEST, CG_USE, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_IMUL2, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_IMUL3, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_NEG, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_NOT, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_SHL, CG_USE | CG_DEF, CG_USE, 0, 0, X64_RCX, 0, 0, 0 },
	{ X64_SHR, CG_USE | CG_DEF, CG_USE, 0, 0, X64_RCX, 0, 0, 0 },
	{ X64_SAR, CG_USE | CG_DEF, CG_USE, 0, 0, X64_RCX, 0, 0, 0 },
	{ X64_CQTO, CG_DEF, CG_USE, 0, X64_RDX, X64_RAX, 0, 0, 0 },
	{ X64_CLTD, CG_DEF, CG_USE, 0, X64_RDX, X64_RAX, 0, 0, 0 },
	{ X64_IDIV, CG_USE | CG_DEF, CG_USE | CG_DEF, CG_USE, X64_RAX, X64_RDX, 0, 0, 0 },
	{ X64_DIV, CG_USE | CG_DEF, CG_USE | CG_DEF, CG_USE, X64_RAX, X64_RDX, 0, 0, 0 },
	{ X64_SETCC, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_JCC, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ X64_JMP, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ X64_JMP_TABLE, CG_USE, 0, 0, 0, 0, 0, 1, 0 },
	{ X64_JT_TARGET, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ X64_PUSH, CG_USE, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_POP, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_ALLOCA_ADDR, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_MOVSS, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 1 },
	{ X64_MOVSD, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 1 },
	{ X64_MOVAPS, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 1 },
	{ X64_MOVQ_TO_GPR, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_MOVQ_TO_XMM, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_ADDSS, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_ADDSD, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_SUBSS, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_SUBSD, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_MULSS, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_MULSD, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_DIVSS, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_DIVSD, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_UCOMISS, CG_USE, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_UCOMISD, CG_USE, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_XMM_ZERO, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_CVTSI2SS, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_CVTSI2SD, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_CVTTSS2SI, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_CVTTSD2SI, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_CVTSS2SD, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_CVTSD2SS, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_FLD, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_FSTP, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_FILD, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_FISTP, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_FARITH, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_FCHS, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_FUCOMIP, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_FPOP, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_FNSTCW, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_FLDCW, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_XCHG, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_LOCK_XADD, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_LOCK_CMPXCHG, CG_USE | CG_DEF, CG_USE, 0, X64_RAX, 0, 0, 0, 0 },
	{ X64_LOCK_ADD, 0, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_LOCK_AND, 0, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_LOCK_OR, 0, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_LOCK_XOR, 0, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ X64_MFENCE, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_FS_BASE, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_UD2, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ X64_MUL1, CG_USE | CG_DEF, CG_DEF, CG_USE, X64_RAX, X64_RDX, 0, 0, 0 },
	{ X64_IMUL1, CG_USE | CG_DEF, CG_DEF, CG_USE, X64_RAX, X64_RDX, 0, 0, 0 },
	{ X64_ROL, CG_USE | CG_DEF, CG_USE, 0, 0, X64_RCX, 0, 0, 0 }
};

/* Counts the registers of a CG_REG_NONE-terminated list; a NULL list is empty. */
static unsigned
list_length(
	const cg_reg *list)
{
	unsigned count;

	/* A missing list has no register. */
	if (list == NULL)
		return 0;

	count = 0;
	while (list[count] != CG_REG_NONE)
		count++;

	/* Succeeded: the number of registers. */
	return count;
}

/* Tells whether a list holds a register. */
static int
list_has(
	const cg_reg *list,
	cg_reg reg)
{
	unsigned number;

	/* A missing list has none. */
	if (list == NULL)
		return 0;

	for (number = 0;
	     list[number] != CG_REG_NONE;
	     number++) {
		if (list[number] == reg)
			return 1;
	}

	/* Not in the list. */
	return 0;
}

/* Builds an instruction of an opcode whose operands are the virtual registers 0, 1, 2 of 8 bytes. */
static struct cg_inst
make_register_inst(
	uint32_t opcode)
{
	struct cg_inst inst;

	/* Three register operands, which every opcode of the table takes in its register form. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = opcode;
	inst.operand_count = 3;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 8);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE + 1, 8);
	inst.op[2] = cg_opd_reg(CG_VREG_BASE + 2, 8);
	return inst;
}

/* Checks operand info every opcode: the uses, definitions, fixed registers and flags of each MIR opcode. */
static void
test_operand_info_every_opcode(void)
{
	unsigned char seen[X64_OP_LIMIT];
	struct cg_operand_info info;
	struct cg_inst inst;
	unsigned long failures_before;
	unsigned row;
	unsigned opcode;

	memset(seen, 0, sizeof(seen));

	/* The names table must be in the order of the opcodes. */
	CHECK_STR(opcode_names[X64_MOV], "MOV");
	CHECK_STR(opcode_names[X64_JMP_TABLE], "JMP_TABLE");
	CHECK_STR(opcode_names[X64_FS_BASE], "FS_BASE");

	/* Asks about each opcode in register form and compares with the table. */
	for (row = 0;
	     row < sizeof(info_rows) / sizeof(info_rows[0]);
	     row++) {
		failures_before = check_failures;
		seen[info_rows[row].opcode]++;
		inst = make_register_inst(info_rows[row].opcode);
		ask_operand_info(&inst, &info);
		CHECK_U64(info.flags[0], info_rows[row].flags0);
		CHECK_U64(info.flags[1], info_rows[row].flags1);
		CHECK_U64(info.flags[2], info_rows[row].flags2);
		CHECK_U64(info.fixed[0], info_rows[row].fixed0);
		CHECK_U64(info.fixed[1], info_rows[row].fixed1);
		CHECK_U64(info.fixed[2], info_rows[row].fixed2);
		CHECK_U64(info.is_terminator, info_rows[row].terminator);
		CHECK_U64(info.is_copy, info_rows[row].copy);
		CHECK_U64(info.is_call, 0);
		CHECK_U64(list_length(info.clobbers), 0);
		CHECK_U64(list_length(info.implicit_defs), 0);
		if (check_failures != failures_before)
			printf("  in opcode %s\n", opcode_names[info_rows[row].opcode]);
	}

	/* The four that are not in the table are checked below. */
	seen[X64_CALL]++;
	seen[X64_RET]++;
	seen[X64_TLS_GD]++;
	seen[X64_ASM]++;

	/* Every opcode has exactly one description. */
	for (opcode = 1;
	     opcode < X64_OP_LIMIT;
	     opcode++)
		CHECK_U64(seen[opcode], 1);

	/* A move is a copy only between two full-width registers: a 32-bit move clears the upper half, and a move to or from memory is no copy. */
	inst = make_register_inst(X64_MOV);
	inst.operand_count = 2;
	inst.op[0].size = 4;
	inst.op[1].size = 4;
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	inst.op[0].size = 8;
	inst.op[1] = cg_opd_mem(CG_VREG_BASE + 1, CG_REG_NONE, 1, 0, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	inst.op[1] = cg_opd_imm(5, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	inst.op[1] = cg_opd_reg(CG_VREG_BASE + 1, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	inst.op[0].size = 4;
	inst.op[1] = cg_opd_reg(CG_VREG_BASE + 1, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);
	inst.op[0].size = 8;

	/* A shift by an immediate fixes no register. */
	inst = make_register_inst(X64_SHL);
	inst.operand_count = 2;
	inst.op[1] = cg_opd_imm(3, 1);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.fixed[1], CG_REG_NONE);

	/* A call reads the argument registers its packed operand names and writes the result registers, and destroys the caller-saved ones. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = X64_CALL;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_sym(3, 0, CG_REF_CALL);
	inst.op[1] = cg_opd_imm((int64_t)(2U | (1U << 4) | (1U << 8) | (16U << 16)), 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_call, 1);
	CHECK_U64(info.is_terminator, 0);
	CHECK_U64(list_length(info.implicit_uses), 4);
	CHECK(list_has(info.implicit_uses, X64_RDI));
	CHECK(list_has(info.implicit_uses, X64_RSI));
	CHECK(list_has(info.implicit_uses, X64_XMM0));
	CHECK(list_has(info.implicit_uses, X64_RAX));
	CHECK(!list_has(info.implicit_uses, X64_RDX));
	CHECK_U64(list_length(info.implicit_defs), 4);
	CHECK(list_has(info.implicit_defs, X64_RAX));
	CHECK(list_has(info.implicit_defs, X64_RDX));
	CHECK(list_has(info.implicit_defs, X64_XMM0));
	CHECK(list_has(info.implicit_defs, X64_XMM1));
	CHECK(list_has(info.clobbers, X64_RAX));
	CHECK(list_has(info.clobbers, X64_RCX));
	CHECK(list_has(info.clobbers, X64_R11));
	CHECK(list_has(info.clobbers, X64_XMM15));
	CHECK(!list_has(info.clobbers, X64_RBX));
	CHECK(!list_has(info.clobbers, X64_R12));
	CHECK(!list_has(info.clobbers, X64_RBP));
	CHECK(!list_has(info.clobbers, X64_RSP));

	/* A call through a register reads it. */
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 8);
	inst.op[1] = cg_opd_imm(0, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], CG_USE);
	CHECK_U64(list_length(info.implicit_uses), 0);

	/* A return reads the result registers its mask names, and is a terminator. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = X64_RET;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_imm(15, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_terminator, 1);
	CHECK_U64(list_length(info.implicit_uses), 4);
	CHECK(list_has(info.implicit_uses, X64_RAX));
	CHECK(list_has(info.implicit_uses, X64_RDX));
	CHECK(list_has(info.implicit_uses, X64_XMM0));
	CHECK(list_has(info.implicit_uses, X64_XMM1));

	inst.op[0] = cg_opd_imm(2, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 1);
	CHECK(list_has(info.implicit_uses, X64_RDX));

	inst.op[0] = cg_opd_imm(0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 0);

	/* The general-dynamic thread-local sequence is a call that returns its address in rax. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = X64_TLS_GD;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_sym(3, 0, CG_REF_TLS_GD);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_call, 1);
	CHECK(list_has(info.implicit_defs, X64_RAX));
	CHECK(list_has(info.clobbers, X64_RDI));
}

/* Checks operand info before lower: a call and a return are described right, with no lowering done first. */
static void
test_operand_info_before_lower(void)
{
	struct cg_operand_info info;
	struct cg_inst inst;

	/* This test runs before any function is lowered, so the tables of implicit uses must be filled by the question itself. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = X64_CALL;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_sym(3, 0, CG_REF_CALL);
	inst.op[1] = cg_opd_imm(6, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 6);
	CHECK_U64(info.implicit_uses[0], X64_RDI);
	CHECK_U64(info.implicit_uses[1], X64_RSI);
	CHECK_U64(info.implicit_uses[2], X64_RDX);
	CHECK_U64(info.implicit_uses[3], X64_RCX);
	CHECK_U64(info.implicit_uses[4], X64_R8);
	CHECK_U64(info.implicit_uses[5], X64_R9);

	memset(&inst, 0, sizeof(inst));
	inst.opcode = X64_RET;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_imm(5, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 2);
	CHECK_U64(info.implicit_uses[0], X64_RAX);
	CHECK_U64(info.implicit_uses[1], X64_XMM0);
}

/* Checks successors: each terminator names the blocks it can reach, and the flow graph of a lowered function is right. */
static void
test_successors(void)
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

	/* A conditional jump names its target; the jump after it names the other. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = X64_JCC;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_imm(X64_CC_NE, 4);
	inst.op[1] = cg_opd_block(7);
	x64_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 7);

	zc_vec_truncate(&succs, 0);
	inst.opcode = X64_JMP;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_block(9);
	x64_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 9);

	zc_vec_truncate(&succs, 0);
	inst.opcode = X64_JT_TARGET;
	inst.op[0] = cg_opd_block(4);
	x64_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 4);

	/* A return and the jump that reads the table index name nothing: the entries after it do. */
	zc_vec_truncate(&succs, 0);
	inst.opcode = X64_RET;
	inst.op[0] = cg_opd_imm(0, 4);
	x64_successors(&inst, &succs);
	CHECK_U64(succs.count, 0);

	inst.opcode = X64_JMP_TABLE;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 8);
	inst.op[1] = cg_opd_imm(0, 4);
	x64_successors(&inst, &succs);
	CHECK_U64(succs.count, 0);
	zc_vec_free(&succs);

	/* The flow graph of a switch: the entry jumps to the first block, which reaches the default and the table block; the table block reaches each distinct target once. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		block = cg_block_at(&fx.func, 0);
		CHECK_U64(block->succs.count, 1);
		CHECK_U64(*(const uint32_t *)zc_vec_at(&block->succs, 0), 1);

		block = cg_block_at(&fx.func, 1);
		CHECK_U64(block->succs.count, 2);
		CHECK_U64(*(const uint32_t *)zc_vec_at(&block->succs, 0), 5);
		CHECK_U64(*(const uint32_t *)zc_vec_at(&block->succs, 1), 6);

		block = cg_block_at(&fx.func, 6);
		CHECK_U64(block->succs.count, 4);
		CHECK_U64(*(const uint32_t *)zc_vec_at(&block->succs, 0), 2);
		CHECK_U64(*(const uint32_t *)zc_vec_at(&block->succs, 1), 3);
		CHECK_U64(*(const uint32_t *)zc_vec_at(&block->succs, 2), 4);
		CHECK_U64(*(const uint32_t *)zc_vec_at(&block->succs, 3), 5);

		block = cg_block_at(&fx.func, 2);
		CHECK_U64(block->succs.count, 0);
	}

	fixture_close(&fx);
}

/* Checks that what the machine description says about the registers holds for the allocator: a function with a call, a division and a shift allocates. */
static void
test_lower_allocates_with_target_tables(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = sdiv.i64 v1, v2",
		"  v4 = shl.i64 v3, v2",
		"  v5 = call.i64 $g(i64 v4, i64 v3)",
		"  v6 = add.i64 v5, v3",
		"  ret v6",
		"}",
		NULL
	};
	struct fixture fx;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	int status;
	unsigned virtual_registers;
	unsigned operand_number;

	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		/* The value that lives across the call must be in a callee-saved register, and no virtual register is left. */
		status = cg_allocate(&fx.func, &x64_cg_target_ops, 0, &fx.diag);
		CHECK_I64(status, 0);
		status = cg_verify(&fx.func, &x64_cg_target_ops, 1, &fx.diag);
		CHECK_I64(status, 0);

		virtual_registers = 0;
		for (block_number = 0;
		     block_number < cg_block_count(&fx.func);
		     block_number++) {
			block = cg_block_at(&fx.func, block_number);
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				for (operand_number = 0;
				     operand_number < inst->operand_count;
				     operand_number++) {
					if (inst->op[operand_number].kind == CG_OPD_REG && cg_reg_is_virtual(inst->op[operand_number].u.reg))
						virtual_registers++;
				}
			}
		}

		CHECK_U64(virtual_registers, 0);
		CHECK_U64(fx.func.has_calls, 1);
		CHECK(fx.func.used_callee_saved != 0);
		CHECK_U64(fx.func.used_callee_saved & ~(((uint64_t)1 << X64_RBX) | ((uint64_t)1 << X64_R12) | ((uint64_t)1 << X64_R13) | ((uint64_t)1 << X64_R14) | ((uint64_t)1 << X64_R15)), 0);
	}

	fixture_close(&fx);
}

/* Checks that a list of registers is exactly the expected one. */
static void
check_register_list(
	const char *name,
	const cg_reg *list,
	const cg_reg *expected,
	unsigned count)
{
	unsigned number;
	unsigned long failures_before;

	/* Same length, same registers in the same order, and nothing after. */
	failures_before = check_failures;
	CHECK_U64(list_length(list), count);
	for (number = 0;
	     number < count && list_length(list) == count;
	     number++)
		CHECK_U64(list[number], expected[number]);

	if (check_failures != failures_before)
		printf("  in list %s\n", name);
}

/* Checks register classes: the two classes of the machine description are what the allocator is promised. */
static void
test_register_classes(void)
{
	static const cg_reg general_allocatable[12] = {
		X64_RAX, X64_RCX, X64_RDX, X64_RSI, X64_RDI, X64_R8, X64_R9,
		X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15
	};
	static const cg_reg general_scratch[2] = { X64_R10, X64_R11 };
	static const cg_reg xmm_allocatable[14] = {
		X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3, X64_XMM4, X64_XMM5, X64_XMM6,
		X64_XMM7, X64_XMM8, X64_XMM9, X64_XMM10, X64_XMM11, X64_XMM12, X64_XMM13
	};
	static const cg_reg xmm_scratch[2] = { X64_XMM14, X64_XMM15 };
	static const cg_reg caller_saved[25] = {
		X64_RAX, X64_RCX, X64_RDX, X64_RSI, X64_RDI, X64_R8, X64_R9, X64_R10, X64_R11,
		X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3, X64_XMM4, X64_XMM5, X64_XMM6, X64_XMM7,
		X64_XMM8, X64_XMM9, X64_XMM10, X64_XMM11, X64_XMM12, X64_XMM13, X64_XMM14, X64_XMM15
	};
	const struct cg_reg_class *general;
	const struct cg_reg_class *xmm;
	struct cg_operand_info info;
	struct cg_inst inst;

	CHECK(x64_cg_target_ops.target == &zc_target_x86_64);
	CHECK_U64(x64_cg_target_ops.class_count, 2);
	CHECK(x64_cg_target_ops.lower_function == x64_lower_function);
	CHECK(x64_cg_target_ops.operand_info == x64_operand_info);
	CHECK(x64_cg_target_ops.successors == x64_successors);
	CHECK(x64_cg_target_ops.spill_code == x64_spill_code);
	CHECK(x64_cg_target_ops.finish_frame == x64_finish_frame);
	CHECK(x64_cg_target_ops.emit_body == x64_emit_body);
	CHECK(x64_cg_target_ops.register_name == x64_register_name);

	/* The classes are indexed by X64_CLASS_GPR and X64_CLASS_XMM. */
	general = &x64_cg_target_ops.classes[X64_CLASS_GPR];
	xmm = &x64_cg_target_ops.classes[X64_CLASS_XMM];
	CHECK_STR(general->name, "gpr");
	CHECK_STR(xmm->name, "xmm");
	CHECK_U64(general->spill_size, 8);
	CHECK_U64(xmm->spill_size, 8);
	check_register_list("general allocatable", general->allocatable, general_allocatable, 12);
	check_register_list("general scratch", general->scratch, general_scratch, 2);
	check_register_list("xmm allocatable", xmm->allocatable, xmm_allocatable, 14);
	check_register_list("xmm scratch", xmm->scratch, xmm_scratch, 2);

	/* Only rbx and r12 to r15 survive a call; no XMM register does. */
	CHECK_U64(general->callee_saved, ((uint64_t)1 << X64_RBX) | ((uint64_t)1 << X64_R12) | ((uint64_t)1 << X64_R13) | ((uint64_t)1 << X64_R14) | ((uint64_t)1 << X64_R15));
	CHECK_U64(xmm->callee_saved, 0);

	/* A call destroys exactly the caller-saved registers. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = X64_CALL;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_sym(3, 0, CG_REF_CALL);
	inst.op[1] = cg_opd_imm(0, 8);
	ask_operand_info(&inst, &info);
	check_register_list("clobbers", info.clobbers, caller_saved, 25);
}

/* Checks lower floating operations: one function that uses every floating operation lowers and passes the machine rules; its machine code is checked by the floating-point tests. */
static void
test_lower_floating_operations(void)
{
	static const char *const floats_ir[] = {
		"func $floats global () -> f64 {",
		"b0:",
		"  v1 = const.f32 0x3f800000",
		"  v2 = const.f64 0x3ff0000000000000",
		"  v3 = const.f80 0x3fff:0x8000000000000000",
		"  v4 = fadd.f64 v2, v2",
		"  v5 = fsub.f64 v4, v2",
		"  v6 = fmul.f64 v5, v2",
		"  v7 = fdiv.f64 v6, v2",
		"  v8 = fneg.f64 v7",
		"  v9 = fcmp.feq.f64 v8, v2",
		"  v10 = fcmp.fne.f64 v8, v2",
		"  v11 = fcmp.flt.f64 v8, v2",
		"  v12 = fcmp.fle.f64 v8, v2",
		"  v13 = fcmp.fgt.f64 v8, v2",
		"  v14 = fcmp.fge.f64 v8, v2",
		"  v15 = sitofp.f64.i32 v9",
		"  v16 = uitofp.f64.i32 v10",
		"  v17 = fptosi.i32.f64 v15",
		"  v18 = fptoui.i32.f64 v16",
		"  v19 = fpext.f64.f32 v1",
		"  v20 = fptrunc.f32.f64 v19",
		"  v21 = fadd.f32 v1, v20",
		"  v22 = fpext.f80.f64 v2",
		"  v23 = fptrunc.f64.f80 v22",
		"  v24 = fneg.f80 v3",
		"  v25 = fadd.f80 v3, v24",
		"  ret v23",
		"}",
		NULL
	};
	struct fixture fx;

	/* Lowers the function; the fixture checks that it succeeds and satisfies the machine rules. */
	fixture_parse(&fx, floats_ir);
	if (fx.parsed)
		fixture_lower(&fx, "floats");

	fixture_close(&fx);
}

/* Checks lower c17 operations: the stack save and restore and the atomics are lowered with the rest, so that every IR operation has a lowering test. */
static void
test_lower_c17_operations(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = stacksave",
		"  stackrestore v3",
		"  v4 = atomic.load.i32 [v1] seq_cst",
		"  atomic.store.i32 [v1], v2 relaxed",
		"  v5 = atomic.rmw.add.i32 [v1], v2 seq_cst",
		"  v6 = cmpxchg.i32 [v1], [v1], v2 seq_cst seq_cst",
		"  fence seq_cst",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: MOV v2.8, %rsp.8",
		"1: MOV %rsp.8, v2.8",
		"1: MOV v3.4, [v0+0].4",
		"1: MOV [v0+0].4, v1.4",
		"1: MOV v4.4, v1.4",
		"1: LOCK_XADD v4.4, [v0+0].4",
		"1: MOV %rax.4, [v0+0].4",
		"1: LOCK_CMPXCHG %rax.4, v1.4, [v0+0].4",
		"1: SETCC v6.1, E",
		"1: JCC E, b3",
		"1: JMP b2",
		"2: MOV [v0+0].4, %rax.4",
		"2: JMP b3",
		"3: MOVZX v5.4, v6.1",
		"3: MFENCE",
		"3: MOV %rax.4, v3.4",
		"3: RET mask=1",
		NULL
	};

	expect_function("c17 operations", ir, "f", -1, expected);
}

/* Checks the frame address: the frame pointer register is copied into the result. */
static void
test_lower_frameaddr(void)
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
		"0: JMP b1",
		"1: MOV v0.8, %rbp.8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};

	expect_function("frame address", ir, "f", -1, expected);
}

/* Checks the return address: it is loaded from just above the saved rbp. */
static void
test_lower_retaddr(void)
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
		"0: JMP b1",
		"1: MOV v0.8, [%rbp+8].8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};

	expect_function("return address", ir, "f", -1, expected);
}

/* Checks unsigned and signed 64-bit high-multiply lowering and RAX/RDX operand roles. */
static void
test_lower_mulh(void)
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
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.8, %rsi.8",
		"0: JMP b1",
		"1: MOV %rax.8, v0.8",
		"1: MUL1 %rax.8, %rdx.8, v1.8",
		"1: MOV v2.8, %rdx.8",
		"1: MOV %rax.8, v2.8",
		"1: IMUL1 %rax.8, %rdx.8, v1.8",
		"1: MOV v3.8, %rdx.8",
		"1: MOV %rax.8, v3.8",
		"1: RET mask=1",
		NULL
	};
	struct fixture fx;
	struct cg_operand_info info;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned mul1_count;
	unsigned imul1_count;

	/* Verifies the exact lowered instruction sequence, opcodes, operands, and RAX/RDX moves. */
	expect_function("high multiply", ir, "h", -1, expected);

	/* Verifies the fixed RAX (input and overwritten low half) and RDX (upper 64-bit output) roles. */
	fixture_parse(&fx, ir);
	CHECK(fx.parsed);
	if (!fx.parsed) {
		fixture_close(&fx);
		return;
	}

	fixture_lower(&fx, "h");
	mul1_count = 0;
	imul1_count = 0;
	for (block_number = 0;
	     block_number < cg_block_count(&fx.func);
	     block_number++) {
		block = cg_block_at(&fx.func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != X64_MUL1 && inst->opcode != X64_IMUL1)
				continue;

			if (inst->opcode == X64_MUL1)
				mul1_count++;
			else
				imul1_count++;

			CHECK_U64(inst->operand_count, 3);
			CHECK_U64(inst->op[0].kind, CG_OPD_REG);
			CHECK_U64(inst->op[0].u.reg, X64_RAX);
			CHECK_U64(inst->op[0].size, 8);
			CHECK_U64(inst->op[1].kind, CG_OPD_REG);
			CHECK_U64(inst->op[1].u.reg, X64_RDX);
			CHECK_U64(inst->op[1].size, 8);
			CHECK_U64(inst->op[2].kind, CG_OPD_REG);
			CHECK_U64(inst->op[2].size, 8);

			ask_operand_info(inst, &info);
			CHECK_U64(info.flags[0], CG_USE | CG_DEF);
			CHECK_U64(info.fixed[0], X64_RAX);
			CHECK_U64(info.flags[1], CG_DEF);
			CHECK_U64(info.fixed[1], X64_RDX);
			CHECK_U64(info.flags[2], CG_USE);
			CHECK_U64(info.fixed[2], CG_REG_NONE);
		}
	}

	CHECK_U64(mul1_count, 1);
	CHECK_U64(imul1_count, 1);
	fixture_close(&fx);
}

/* One operand a hand-written expectation of an inline assembly statement: its kind, register, size and constant. */
struct asm_operand_expectation {
	enum cg_asm_kind kind;
	cg_reg reg;
	unsigned size;
	int64_t imm;
};

/* Checks a CG_REG_NONE-terminated register list against the expected registers (ended by CG_REG_NONE). */
static void
check_asm_register_list(
	const char *what,
	const cg_reg *actual,
	const cg_reg *expected)
{
	unsigned position;

	/* Every expected register is there, in order, and nothing follows. */
	for (position = 0;
	     expected[position] != CG_REG_NONE;
	     position++) {
		CHECK_U64(actual[position], expected[position]);
		if (actual[position] != expected[position]) {
			printf("  in the %s list, entry %u\n", what, position);
			return;
		}
	}

	CHECK_U64(actual[position], CG_REG_NONE);
}

/* Lowers one function of IR text and checks its machine code, the description of its inline assembly statement and the callee-saved set. */
static void
expect_asm_function(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	const char *const *expected_lines,
	unsigned operand_count,
	const struct asm_operand_expectation *operands,
	const cg_reg *uses,
	const cg_reg *defs,
	const cg_reg *clobbers,
	uint64_t callee_saved)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	const struct cg_inst *inst;
	const struct cg_asm *description;
	struct cg_operand_info info;
	unsigned number;

	fixture_parse(&fx, ir_lines);
	if (fx.parsed)
		fixture_lower(&fx, function);

	if (fx.lowered) {
		/* The machine code, line by line. */
		zc_buf_init(&actual);
		zc_buf_init(&expected);
		print_function(&actual, &fx.module, &fx.func);
		join_lines(&expected, expected_lines);
		zc_buf_putc(&expected, 0);
		compare_text(name, (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);

		/* The description of the statement. */
		inst = find_instruction(&fx.func, X64_ASM, 0);
		CHECK(inst != NULL);
		if (inst != NULL) {
			description = inst->inline_asm;
			CHECK(description != NULL);
			CHECK_U64(inst->operand_count, 0);
			CHECK_U64(description->operand_count, operand_count);
			for (number = 0;
			     number < operand_count && number < description->operand_count;
			     number++) {
				CHECK_U64(description->operands[number].kind, operands[number].kind);
				if (operands[number].kind == CG_ASM_IMM) {
					CHECK_I64(description->operands[number].imm, operands[number].imm);
				} else {
					CHECK_U64(description->operands[number].reg, operands[number].reg);
				}

				if (operands[number].kind == CG_ASM_REG)
					CHECK_U64(description->operands[number].size, operands[number].size);
			}

			check_asm_register_list("uses", description->uses, uses);
			check_asm_register_list("defs", description->defs, defs);
			check_asm_register_list("clobbers", description->clobbers, clobbers);

			/* The operand information of the statement is those three lists. */
			ask_operand_info(inst, &info);
			CHECK(info.implicit_uses == description->uses);
			CHECK(info.implicit_defs == description->defs);
			CHECK(info.clobbers == description->clobbers);
		}

		CHECK_U64(fx.func.used_callee_saved, callee_saved);
	}

	fixture_close(&fx);
}

/* Lowers one function of IR text and checks the register of every operand of its inline assembly statement (places ends with CG_REG_NONE). */
static void
expect_asm_places(
	const char *const *ir_lines,
	const char *function,
	const cg_reg *places)
{
	struct fixture fx;
	const struct cg_inst *inst;
	unsigned number;

	fixture_parse(&fx, ir_lines);
	if (fx.parsed)
		fixture_lower(&fx, function);

	/* The function lowers, and each operand is where it is expected. */
	CHECK(fx.lowered);
	if (fx.lowered) {
		inst = find_instruction(&fx.func, X64_ASM, 0);
		CHECK(inst != NULL);
		for (number = 0;
		     inst != NULL && places[number] != CG_REG_NONE;
		     number++) {
			CHECK(number < inst->inline_asm->operand_count);
			if (number >= inst->inline_asm->operand_count)
				break;

			CHECK_U64(inst->inline_asm->operands[number].reg, places[number]);
		}
	}

	fixture_close(&fx);
}

/* Lowers function name of ir_lines and checks that the lowering refuses it with a diagnostic that holds needle. */
static void
expect_asm_refused(
	const char *const *ir_lines,
	const char *name,
	const char *needle)
{
	struct fixture fx;
	struct cg_func out;
	FILE *sink;
	char message[512];
	size_t length;
	int status;

	fixture_parse(&fx, ir_lines);
	if (fx.parsed) {
		sink = tmpfile();
		CHECK(sink != NULL);
		if (sink != NULL) {
			zc_diag_init(&fx.diag, "test_x64_isel", sink);
			fx.ir = fixture_function(&fx, name);
			cg_func_init(&out, &fx.arena, name);
			status = x64_lower_function(&out, &fx.module, fx.ir, &fx.diag);
			CHECK_I64(status, -1);
			fflush(sink);
			rewind(sink);
			length = fread(message, 1, sizeof(message) - 1, sink);
			message[length] = '\0';
			CHECK(strstr(message, needle) != NULL);
			cg_func_free(&out);
			fclose(sink);
		}
	}

	fixture_close(&fx);
}

/* Checks lower asm: fixed letters, the order registers are chosen in, matching inputs, constants and clobbers. */
static void
test_lower_asm(void)
{
	static const char *const fixed_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"  slot s1 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = slotaddr s1",
		"  asm \"cpuid\" (out a.i32 [v2], out b.i32 [v3], in a.i32 v1, in c.i32 0) !volatile",
		"  v4 = load.i32 [v2+0] align 4",
		"  v5 = load.i32 [v3+0] align 4",
		"  v6 = add.i32 v4, v5",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const fixed_mir[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: LEA v1.8, [s0+0].8",
		"1: LEA v2.8, [s1+0].8",
		"1: MOV %rax.4, v0.4",
		"1: MOV %rcx.4, $0",
		"1: ASM",
		"1: MOV [v1+0].4, %rax.4",
		"1: MOV [v2+0].4, %rbx.4",
		"1: MOV v3.4, [v1+0].4",
		"1: MOV v4.4, [v2+0].4",
		"1: MOV v5.8, v3.8",
		"1: ADD v5.4, v4.4",
		"1: MOV %rax.4, v5.4",
		"1: RET mask=1",
		NULL
	};
	static const struct asm_operand_expectation fixed_operands[4] = {
		{ CG_ASM_REG, X64_RAX, 4, 0 }, { CG_ASM_REG, X64_RBX, 4, 0 },
		{ CG_ASM_REG, X64_RAX, 4, 0 }, { CG_ASM_REG, X64_RCX, 4, 0 }
	};
	static const cg_reg fixed_uses[] = { X64_RAX, X64_RCX, CG_REG_NONE };
	static const cg_reg fixed_defs[] = { X64_RAX, X64_RBX, CG_REG_NONE };
	static const cg_reg none[] = { CG_REG_NONE };

	static const char *const chosen_ir[] = {
		"func $g global (i64 v1, i64 v2) -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  asm \"T\" (out& r.i64 [v3], in r.i64 v1, in m.void [v2]) clobber(\"rax\", \"rcx\")",
		"  v4 = load.i64 [v3+0] align 8",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const chosen_mir[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.8, %rsi.8",
		"0: JMP b1",
		"1: LEA v2.8, [s0+0].8",
		"1: MOV %rsi.8, v0.8",
		"1: MOV %rdi.8, v1.8",
		"1: ASM",
		"1: MOV [v2+0].8, %rdx.8",
		"1: MOV v3.8, [v2+0].8",
		"1: MOV %rax.8, v3.8",
		"1: RET mask=1",
		NULL
	};
	static const struct asm_operand_expectation chosen_operands[3] = {
		{ CG_ASM_REG, X64_RDX, 8, 0 }, { CG_ASM_REG, X64_RSI, 8, 0 }, { CG_ASM_MEM, X64_RDI, 0, 0 }
	};
	static const cg_reg chosen_uses[] = { X64_RSI, X64_RDI, CG_REG_NONE };
	static const cg_reg chosen_defs[] = { X64_RDX, CG_REG_NONE };
	static const cg_reg chosen_clobbers[] = { X64_RAX, X64_RCX, CG_REG_NONE };

	static const char *const matched_ir[] = {
		"func $h global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"addl %2, %0\" (out r.i32 [v2], in 0.i32 v1, in i.i32 40) clobber(\"rbx\", \"r12\")",
		"  v3 = load.i32 [v2+0] align 4",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const matched_mir[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: LEA v1.8, [s0+0].8",
		"1: MOV %rax.4, v0.4",
		"1: ASM",
		"1: MOV [v1+0].4, %rax.4",
		"1: MOV v2.4, [v1+0].4",
		"1: MOV %rax.4, v2.4",
		"1: RET mask=1",
		NULL
	};
	static const struct asm_operand_expectation matched_operands[3] = {
		{ CG_ASM_REG, X64_RAX, 4, 0 }, { CG_ASM_REG, X64_RAX, 4, 0 }, { CG_ASM_IMM, 0, 0, 40 }
	};
	static const cg_reg matched_uses[] = { X64_RAX, CG_REG_NONE };
	static const cg_reg matched_defs[] = { X64_RAX, CG_REG_NONE };
	static const cg_reg matched_clobbers[] = { X64_RBX, X64_R12, CG_REG_NONE };

	static const char *const later_ir[] = {
		"func $k global (i32 v1, i32 v2) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  asm \"T\" (out a.i32 [v3], in r.i32 v1, in c.i32 v2)",
		"  v4 = load.i32 [v3+0] align 4",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const later_mir[] = {
		"0: MOV v0.4, %rdi.4",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: LEA v2.8, [s0+0].8",
		"1: MOV %rdx.4, v0.4",
		"1: MOV %rcx.4, v1.4",
		"1: ASM",
		"1: MOV [v2+0].4, %rax.4",
		"1: MOV v3.4, [v2+0].4",
		"1: MOV %rax.4, v3.4",
		"1: RET mask=1",
		NULL
	};
	static const struct asm_operand_expectation later_operands[3] = {
		{ CG_ASM_REG, X64_RAX, 4, 0 }, { CG_ASM_REG, X64_RDX, 4, 0 }, { CG_ASM_REG, X64_RCX, 4, 0 }
	};
	static const cg_reg later_uses[] = { X64_RDX, X64_RCX, CG_REG_NONE };
	static const cg_reg later_defs[] = { X64_RAX, CG_REG_NONE };

	static const char *const variable_ir[] = {
		"func $v global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"T\" (out r@rax.i32 [v2], in r@r9.i32 v1)",
		"  v3 = load.i32 [v2+0] align 4",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const variable_mir[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: LEA v1.8, [s0+0].8",
		"1: MOV %r9.4, v0.4",
		"1: ASM",
		"1: MOV [v1+0].4, %rax.4",
		"1: MOV v2.4, [v1+0].4",
		"1: MOV %rax.4, v2.4",
		"1: RET mask=1",
		NULL
	};
	static const struct asm_operand_expectation variable_operands[2] = {
		{ CG_ASM_REG, X64_RAX, 4, 0 }, { CG_ASM_REG, X64_R9, 4, 0 }
	};
	static const cg_reg variable_uses[] = { X64_R9, CG_REG_NONE };
	static const cg_reg variable_defs[] = { X64_RAX, CG_REG_NONE };
	static const char *const saved_ir[] = {
		"func $w global () -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  asm \"T\" (out r@rbx.i32 [v1])",
		"  v2 = load.i32 [v1+0] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const saved_mir[] = {
		"0: JMP b1",
		"1: LEA v0.8, [s0+0].8",
		"1: ASM",
		"1: MOV [v0+0].4, %rbx.4",
		"1: MOV v1.4, [v0+0].4",
		"1: MOV %rax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const struct asm_operand_expectation saved_operands[1] = {
		{ CG_ASM_REG, X64_RBX, 4, 0 }
	};
	static const cg_reg saved_defs[] = { X64_RBX, CG_REG_NONE };

	static const char *const empty_ir[] = {
		"func $e global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"T\" (out r.i32 [v2]) clobber(\"rax\", \"rcx\", \"rdx\", \"rsi\", \"rdi\", \"r8\", \"r9\", \"rbx\", \"r12\", \"r13\", \"r14\", \"r15\")",
		"  v3 = load.i32 [v2+0] align 4",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const scratch_ir[] = {
		"func $s global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6) -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v7 = slotaddr s0",
		"  asm \"syscall\" (out r@rax.i64 [v7], in 0.i64 v1, in r@rdi.i64 v1, in r@rsi.i64 v2, in r@rdx.i64 v3, in r@r10.i64 v4, in r@r8.i64 v5, in r@r9.i64 v6) clobber(\"rcx\", \"r11\")",
		"  v8 = load.i64 [v7+0] align 8",
		"  ret v8",
		"}",
		NULL
	};
	static const char *const high_source_ir[] = {
		"func $hs global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  asm \"T %h0\" (in S.i32 v1)",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const high_clobbered_ir[] = {
		"func $hr global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  asm \"T %h0\" (in r.i32 v1) clobber(\"rax\", \"rcx\", \"rdx\", \"rbx\")",
		"  ret v1",
		"}",
		NULL
	};
	/* Only the matching input is written with %h, and rsi would be the first free register. */
	static const char *const high_matched_ir[] = {
		"func $hm global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"T %h1\" (out r.i32 [v2], in 0.i32 v1) clobber(\"rax\", \"rcx\", \"rdx\")",
		"  v3 = load.i32 [v2+0] align 4",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const high_matched_mir[] = {
		"0: MOV v0.4, %rdi.4",
		"0: JMP b1",
		"1: LEA v1.8, [s0+0].8",
		"1: MOV %rbx.4, v0.4",
		"1: ASM",
		"1: MOV [v1+0].4, %rbx.4",
		"1: MOV v2.4, [v1+0].4",
		"1: MOV %rax.4, v2.4",
		"1: RET mask=1",
		NULL
	};
	static const struct asm_operand_expectation high_matched_operands[2] = {
		{ CG_ASM_REG, X64_RBX, 4, 0 }, { CG_ASM_REG, X64_RBX, 4, 0 }
	};
	static const cg_reg high_matched_uses[] = { X64_RBX, CG_REG_NONE };
	static const cg_reg high_matched_defs[] = { X64_RBX, CG_REG_NONE };
	static const cg_reg high_matched_clobbers[] = { X64_RAX, X64_RCX, X64_RDX, CG_REG_NONE };
	static const char *const high_last_ir[] = {
		"func $hl global () -> void {",
		"  slot s0 size 4 align 4 taken",
		"  slot s1 size 4 align 4 taken",
		"  slot s2 size 4 align 4 taken",
		"  slot s3 size 4 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  v3 = slotaddr s2",
		"  v4 = slotaddr s3",
		"  asm \"T %h3\" (out r.i32 [v1], out r.i32 [v2], out r.i32 [v3], out r.i32 [v4]) clobber(\"rbx\")",
		"  ret",
		"}",
		NULL
	};
	static const cg_reg high_last_places[] = { X64_RAX, X64_RCX, X64_RSI, X64_RDX, CG_REG_NONE };
	static const char *const high_inputs_ir[] = {
		"func $hi global (i32 v1, i32 v2) -> void {",
		"  slot s0 size 4 align 4 taken",
		"  slot s1 size 4 align 4 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  v4 = slotaddr s1",
		"  asm \"T %h2 %h3\" (out& r.i32 [v3], out& r.i32 [v4], in r.i32 v1, in r.i32 v2) clobber(\"rcx\")",
		"  ret",
		"}",
		NULL
	};
	static const cg_reg high_inputs_places[] = { X64_RAX, X64_RSI, X64_RBX, X64_RDX, CG_REG_NONE };
	static const char *const high_first_ir[] = {
		"func $hf global (i32 v1) -> void {",
		"  slot s0 size 4 align 4 taken",
		"  slot s1 size 4 align 4 taken",
		"  slot s2 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = slotaddr s1",
		"  v4 = slotaddr s2",
		"  asm \"T %h3\" (out r.i32 [v2], out r.i32 [v3], out r.i32 [v4], in r.i32 v1)",
		"  ret",
		"}",
		NULL
	};
	static const cg_reg high_first_places[] = { X64_RAX, X64_RCX, X64_RDX, X64_RBX, CG_REG_NONE };
	static const char *const high_variable_ir[] = {
		"func $hv global (i32 v1) -> void {",
		"b0:",
		"  asm \"T %h0\" (in r@r8.i32 v1)",
		"  ret",
		"}",
		NULL
	};
	/* A modifier of another letter and an escaped percent sign ask for nothing: the operand takes the first free register. */
	static const char *const high_escaped_ir[] = {
		"func $he global (i32 v1) -> void {",
		"b0:",
		"  asm \"T %%h0 %b0 %w0\" (in r.i32 v1)",
		"  ret",
		"}",
		NULL
	};
	static const cg_reg high_escaped_places[] = { X64_RAX, CG_REG_NONE };
	/* The first two registers with a high byte are those of a lettered output and a lettered input. */
	static const char *const high_fixed_ir[] = {
		"func $hk global (i32 v1) -> void {",
		"  slot s0 size 4 align 4 taken",
		"  slot s1 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = slotaddr s1",
		"  asm \"T %h1\" (out b.i32 [v2], out r.i32 [v3], in d.i32 v1)",
		"  ret",
		"}",
		NULL
	};
	static const cg_reg high_fixed_places[] = { X64_RBX, X64_RCX, X64_RDX, CG_REG_NONE };
	/* Nothing is written with %h: the letter alone asks for the four registers, and a matching input follows its output. */
	static const char *const letter_q_ir[] = {
		"func $qa global (i32 v1, i32 v2) -> void {",
		"  slot s0 size 4 align 4 taken",
		"  slot s1 size 4 align 4 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  v4 = slotaddr s1",
		"  asm \"T\" (out r.i32 [v3], out Q.i32 [v4], in Q.i32 v1, in 1.i32 v2) clobber(\"rcx\", \"rdx\")",
		"  ret",
		"}",
		NULL
	};
	static const cg_reg letter_q_places[] = { X64_RSI, X64_RBX, X64_RAX, X64_RBX, CG_REG_NONE };
	static const char *const letter_q_variable_ir[] = {
		"func $qv global (i32 v1) -> void {",
		"b0:",
		"  asm \"T\" (in Q@rdx.i32 v1)",
		"  ret",
		"}",
		NULL
	};
	static const cg_reg letter_q_variable_places[] = { X64_RDX, CG_REG_NONE };
	static const char *const letter_q_other_ir[] = {
		"func $qo global (i32 v1) -> void {",
		"b0:",
		"  asm \"T\" (in Q@rsi.i32 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const letter_q_full_ir[] = {
		"func $qf global (i32 v1) -> void {",
		"b0:",
		"  asm \"T\" (in Q.i32 v1, in Q.i32 v1, in Q.i32 v1, in Q.i32 v1, in Q.i32 v1)",
		"  ret",
		"}",
		NULL
	};
	struct fixture fx;
	const struct cg_inst *inst;
	struct cg_operand_info info;

	expect_asm_function("asm fixed registers", fixed_ir, "f", fixed_mir, 4, fixed_operands, fixed_uses, fixed_defs, none, (uint64_t)1 << X64_RBX);
	expect_asm_function("asm chosen registers", chosen_ir, "g", chosen_mir, 3, chosen_operands, chosen_uses, chosen_defs, chosen_clobbers, 0);
	expect_asm_function("asm matched and constant", matched_ir, "h", matched_mir, 3, matched_operands, matched_uses, matched_defs, matched_clobbers, ((uint64_t)1 << X64_RBX) | ((uint64_t)1 << X64_R12));
	expect_asm_function("asm fixed input after a register input", later_ir, "k", later_mir, 3, later_operands, later_uses, later_defs, none, 0);
	expect_asm_function("asm register variables", variable_ir, "v", variable_mir, 2, variable_operands, variable_uses, variable_defs, none, 0);
	expect_asm_function("asm register variable saved", saved_ir, "w", saved_mir, 1, saved_operands, none, saved_defs, none, (uint64_t)1 << X64_RBX);

	/* The operand information of a statement without its description is a fault of the lowering; with one it says nothing else. */
	fixture_parse(&fx, matched_ir);
	if (fx.parsed)
		fixture_lower(&fx, "h");

	if (fx.lowered) {
		inst = find_instruction(&fx.func, X64_ASM, 0);
		CHECK(inst != NULL);
		if (inst != NULL) {
			ask_operand_info(inst, &info);
			CHECK_U64(info.flags[0], 0);
			CHECK_U64(info.flags[1], 0);
			CHECK_U64(info.flags[2], 0);
			CHECK_U64(info.flags[3], 0);
			CHECK_U64(info.is_call, 0);
			CHECK_U64(info.is_terminator, 0);
			CHECK_U64(info.is_copy, 0);
		}
	}

	fixture_close(&fx);

	/* When the clobbers leave no register for an output, the lowering reports it and the function is not lowered. */
	expect_asm_refused(empty_ir, "e", "no register is left for asm operand 0");

	/* A register variable in a spill scratch register would be overwritten by the reload of a later input: the six-argument system call form. */
	expect_asm_refused(scratch_ir, "s", "s: register variable in r10, which this compiler keeps for spill code, is not supported");

	/* A register written with %h is rax, rbx, rcx or rdx: the output of a matching input written with it goes there. */
	expect_asm_function("asm high byte of a matching input", high_matched_ir, "hm", high_matched_mir, 2, high_matched_operands, high_matched_uses, high_matched_defs, high_matched_clobbers, (uint64_t)1 << X64_RBX);

	/* An operand written with %h finds a register whatever comes before it, and takes rbx first, so that the others keep rax, rcx and rdx. */
	expect_asm_places(high_last_ir, "hl", high_last_places);
	expect_asm_places(high_inputs_ir, "hi", high_inputs_places);
	expect_asm_places(high_first_ir, "hf", high_first_places);
	expect_asm_places(high_escaped_ir, "he", high_escaped_places);
	expect_asm_places(high_fixed_ir, "hk", high_fixed_places);

	/* The letter Q is rax, rbx, rcx or rdx: chosen here, or named by a register variable. */
	expect_asm_places(letter_q_ir, "qa", letter_q_places);
	expect_asm_places(letter_q_variable_ir, "qv", letter_q_variable_places);
	expect_asm_refused(letter_q_other_ir, "qo", "qo: asm operand 0 is in rsi, but its constraint Q asks for rax, rbx, rcx or rdx");
	expect_asm_refused(letter_q_full_ir, "qf", "qf: no register is left for asm operand 4");

	/* rsi has no high byte, and clobbers of the four registers that have one leave none for an r operand. */
	expect_asm_refused(high_source_ir, "hs", "hs: asm operand 0 is written with the modifier h, but rsi has no high byte");
	expect_asm_refused(high_variable_ir, "hv", "hv: asm operand 0 is written with the modifier h, but r8 has no high byte");
	expect_asm_refused(high_clobbered_ir, "hr", "hr: no register is left for asm operand 0");
}

/* Checks every ir opcode covered: every IR operation has a lowering test. */
static void
test_every_ir_opcode_covered(void)
{
	unsigned op;

	/* The thread-local address (IR_GLOBALADDR of a thread_local symbol) is lowered by the models of the thread-local storage, tested apart. */
	CHECK_U64(covered_operations[IR_GLOBALADDR], 1);

	/* Every operation was lowered by some test above. */
	for (op = 0;
	     op <= IR_UNREACHABLE;
	     op++) {
		if (!covered_operations[op])
			printf("  no lowering test for %s\n", ir_op_name((enum ir_op)op));

		CHECK_U64(covered_operations[op], 1);
	}
}

/* Checks wide-copy: narrow copy and trunc become full-width copies, and an int loop drops same-register moves after allocation. */
static void
test_lower_wide_copy(void)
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

	/* Without the pass, narrow moves keep their narrow width. */
	fixture_parse(&fx, ir);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		block = cg_block_at(&fx.func, 1);
		inst = cg_inst_at(block, 0);
		CHECK_U64(inst->opcode, X64_MOV);
		CHECK_U64(inst->op[0].size, 4);
		x64_operand_info(inst, &info);
		CHECK_U64(info.is_copy, 0);
	}

	fixture_close(&fx);

	/* With wide-copy, narrow copy and trunc emit 8-byte register moves that operand_info marks as copies. */
	fixture_parse(&fx, ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_WIDE_COPY;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			block = cg_block_at(&fx.func, 1);
			copy_count = 0;
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode != X64_MOV)
					continue;

				x64_operand_info(inst, &info);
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
		status = x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			cg_func_compute_cfg(&fx.func, &x64_cg_target_ops);
			status = cg_allocate(&fx.func, &x64_cg_target_ops, 1, &fx.diag);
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
					if (inst->opcode == X64_MOV &&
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

/* Checks drop-extend: redundant zext/sext become 8-byte copies, while boundary sext stays. */
static void
test_lower_drop_extend(void)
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
	unsigned movzx_count;
	unsigned movsx_count;
	unsigned zext32_count;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t inst_number;
	int status;

	/* With drop-extend and wide-copy: v4 and v6 drop, while v9 (8 bits > 7) keeps movsbq. */
	fixture_parse(&fx, ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			block = cg_block_at(&fx.func, 1);
			movzx_count = 0;
			movsx_count = 0;
			zext32_count = 0;
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode == X64_MOVZX)
					movzx_count++;
				else if (inst->opcode == X64_MOVSX)
					movsx_count++;
				else if (inst->opcode == X64_ZEXT32)
					zext32_count++;
			}

			/* Only icmp's SETCC+MOVZX remains; zext.i64.i32 and sext(v5) are gone, sext(v8) keeps movsbq. */
			CHECK_U64(movzx_count, 1);
			CHECK_U64(zext32_count, 0);
			CHECK_U64(movsx_count, 1);
		}
	}

	fixture_close(&fx);
}

/* Checks load+extend fusion (including volatile) and non-fusion cases. */
static void
test_lower_load_extend_fusion(void)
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
		"  v6 = trunc.i8.i64 v5",
		"  v7 = zext.i64.i8 v4",
		"  v8 = load.i8 [v1] align 1",
		"  v8 = copy.i8 3",
		"  v9 = sext.i64.i8 v8",
		"  v10 = load.i8 [v1] align 1",
		"  br b1",
		"b1:",
		"  v11 = sext.i64.i8 v10",
		"  v12 = add.i64 v3, v7",
		"  v13 = add.i64 v12, v9",
		"  v14 = add.i64 v13, v11",
		"  ret v14",
		"}",
		NULL
	};
	struct fixture fx;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned movzx_count;
	unsigned movsx_count;
	unsigned mov_mem_count;
	int status;

	/* Fused cases: one movzbl, one movswq, one movslq; zext.i64.i32 v3 drops. */
	fixture_parse(&fx, fused_ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		fx.ir->passes = IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND;
		cg_func_init(&fx.func, &fx.arena, "f");
		status = x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			block = cg_block_at(&fx.func, 1);
			movzx_count = 0;
			movsx_count = 0;
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode == X64_MOVZX) {
					CHECK_U64(inst->op[1].kind, CG_OPD_MEM);
					movzx_count++;
				} else if (inst->opcode == X64_MOVSX) {
					CHECK_U64(inst->op[1].kind, CG_OPD_MEM);
					movsx_count++;
				}
			}

			CHECK_U64(movzx_count, 1);
			CHECK_U64(movsx_count, 2);
		}
	}

	fixture_close(&fx);

	/* Unfused cases (store between, 2 uses, 2 defs, different block) keep separate loads and reg->reg movsx. */
	fixture_parse(&fx, unfused_ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "g");
		fx.ir->passes = IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND;
		cg_func_init(&fx.func, &fx.arena, "g");
		status = x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			fx.lowered = 1;
			mov_mem_count = 0;
			movsx_count = 0;
			for (block_number = 0;
			     block_number < cg_block_count(&fx.func);
			     block_number++) {
				block = cg_block_at(&fx.func, block_number);
				for (inst_number = 0;
				     inst_number < cg_inst_count(block);
				     inst_number++) {
					inst = cg_inst_at(block, inst_number);
					if (inst->opcode == X64_MOVSX && inst->op[1].kind == CG_OPD_REG)
						movsx_count++;
					if (inst->opcode == X64_MOVZX && inst->op[1].kind == CG_OPD_MEM)
						mov_mem_count++;
				}
			}

			CHECK_U64(mov_mem_count, 4);
			CHECK_U64(movsx_count, 4);
		}
	}

	fixture_close(&fx);
}

/* Checks x86_64 base + index * scale + disp address folding and its negative conditions. */
static void
test_lower_address_mem_form(void)
{
	static const char indexed_load_ir[] =
	    "func $p_index global (i64 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = sext.i64.i32 v2\n"
	    "  v4 = shl.i64 v3, 2\n"
	    "  v5 = add.i64 v1, v4\n"
	    "  v6 = load.i32 [v5+0] align 4\n"
	    "  ret v6\n"
	    "}\n";
	static const char scales_and_variants_ir[] =
	    "func $scales global (i64 v1, i64 v2) -> i64 {\n"
	    "b0:\n"
	    "  v3 = shl.i64 v2, 1\n"
	    "  v4 = add.i64 v1, v3\n"
	    "  v5 = load.i16 [v4+2] align 2\n"
	    "  v6 = mul.i64 v2, 8\n"
	    "  v7 = add.i64 v6, v1\n"
	    "  v8 = load.i64 [v7+8] align 8\n"
	    "  v9 = add.i64 v1, v2\n"
	    "  v10 = load.i8 [v9+1] align 1\n"
	    "  store.i8 [v9+2], v10 align 1\n"
	    "  v11 = zext.i64.i16 v5\n"
	    "  v12 = add.i64 v11, v8\n"
	    "  ret v12\n"
	    "}\n";
	static const char slot_base_ir[] =
	    "func $slot_base global (i64 v1) -> i32 {\n"
	    "  slot s0 size 32 align 4 local\n"
	    "b0:\n"
	    "  v2 = slotaddr s0\n"
	    "  v3 = shl.i64 v1, 2\n"
	    "  v4 = add.i64 v2, v3\n"
	    "  v5 = load.i32 [v4+0] align 4\n"
	    "  ret v5\n"
	    "}\n";
	static const char f80_ir[] =
	    "func $f80_no_fold global (i64 v1, i64 v2) -> f80 {\n"
	    "b0:\n"
	    "  v3 = shl.i64 v2, 3\n"
	    "  v4 = add.i64 v1, v3\n"
	    "  v5 = load.f80 [v4+0] align 16\n"
	    "  ret v5\n"
	    "}\n";
	static const char multi_def_a_ir[] =
	    "func $multi_def global (i64 v1, i64 v2, i32 v3) -> i32 {\n"
	    "b0:\n"
	    "  v4 = add.i64 v1, v2\n"
	    "  cbr v3, b1, b2\n"
	    "b1:\n"
	    "  v4 = add.i64 v1, v2\n"
	    "  v5 = load.i32 [v4+0] align 4\n"
	    "  ret v5\n"
	    "b2:\n"
	    "  ret 0\n"
	    "}\n";
	static const char cross_block_a_ir[] =
	    "func $cross_block global (i64 v1, i64 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = add.i64 v1, v2\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v4 = load.i32 [v3+0] align 4\n"
	    "  ret v4\n"
	    "}\n";
	static const char stored_val_a_ir[] =
	    "func $stored_val global (i64 v1, i64 v2, i64 v3) -> i32 {\n"
	    "b0:\n"
	    "  v4 = add.i64 v1, v2\n"
	    "  store.i64 [v3+0], v4 align 8\n"
	    "  ret 0\n"
	    "}\n";
	static const char mixed_addr_and_store_ir[] =
	    "func $mixed_use global (i64 v1, i64 v2, i64 v3) -> i32 {\n"
	    "b0:\n"
	    "  v4 = add.i64 v1, v2\n"
	    "  v5 = load.i32 [v4+0] align 4\n"
	    "  store.i64 [v3+0], v4 align 8\n"
	    "  ret v5\n"
	    "}\n";
	static const char redef_b_ir[] =
	    "func $redef_b global (i64 v1, i64 v2, i64 v9) -> i32 {\n"
	    "b0:\n"
	    "  v3 = add.i64 v1, v2\n"
	    "  v4 = load.i32 [v3+0] align 4\n"
	    "  v1 = copy.i64 v9\n"
	    "  v5 = load.i32 [v3+4] align 4\n"
	    "  v6 = add.i32 v4, v5\n"
	    "  ret v6\n"
	    "}\n";
	static const char redef_i_between_shift_and_add_ir[] =
	    "func $redef_i_shift global (i64 v1, i64 v2, i64 v9) -> i32 {\n"
	    "b0:\n"
	    "  v3 = shl.i64 v2, 2\n"
	    "  v2 = copy.i64 v9\n"
	    "  v4 = add.i64 v1, v3\n"
	    "  v5 = load.i32 [v4+0] align 4\n"
	    "  ret v5\n"
	    "}\n";
	struct fixture fx;
	struct zc_buf text;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned shl_count;
	unsigned add_count;
	unsigned mem_indexed_count;
	unsigned lea_slot_count;
	const char *cases[7];
	const char *names[7];
	size_t idx;
	int status;

	/* 1. p[i] load: fails 2-instruction expectation without IR_PASS_ADDRESS, passes with it. */
	zc_diag_init(&fx.diag, "test_x64_isel", stderr);
	zc_arena_init(&fx.arena, 0);
	ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
	status = ir_parse(indexed_load_ir, strlen(indexed_load_ir), "p_index.ir", &fx.module);
	CHECK_I64(status, 0);
	fx.ir = fixture_function(&fx, "p_index");
	fx.ir->passes = 0;
	cg_func_init(&fx.func, &fx.arena, "p_index");
	CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
	block = cg_block_at(&fx.func, 1);
	shl_count = 0;
	mem_indexed_count = 0;
	for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
		inst = cg_inst_at(block, inst_number);
		if (inst->opcode == X64_SHL)
			shl_count++;
		if (inst->opcode == X64_MOV && inst->op[1].kind == CG_OPD_MEM && inst->op[1].u.mem.index != CG_REG_NONE)
			mem_indexed_count++;
	}
	CHECK_U64(shl_count, 1);
	CHECK_U64(mem_indexed_count, 0);
	cg_func_free(&fx.func);
	zc_arena_free(&fx.arena);
	ir_module_free(&fx.module);

	/* Now with IR_PASS_ADDRESS: only MOVSX + MOV [b+i*4] + MOV ret + RET (2 instructions for the load). */
	zc_diag_init(&fx.diag, "test_x64_isel", stderr);
	zc_arena_init(&fx.arena, 0);
	ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
	status = ir_parse(indexed_load_ir, strlen(indexed_load_ir), "p_index.ir", &fx.module);
	CHECK_I64(status, 0);
	fx.ir = fixture_function(&fx, "p_index");
	fx.ir->passes = IR_PASS_ADDRESS;
	cg_func_init(&fx.func, &fx.arena, "p_index");
	CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
	CHECK_I64(cg_verify(&fx.func, &x64_cg_target_ops, 0, &fx.diag), 0);
	block = cg_block_at(&fx.func, 1);
	shl_count = 0;
	add_count = 0;
	mem_indexed_count = 0;
	for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
		inst = cg_inst_at(block, inst_number);
		if (inst->opcode == X64_SHL)
			shl_count++;
		if (inst->opcode == X64_ADD)
			add_count++;
		if (inst->opcode == X64_MOV && inst->op[1].kind == CG_OPD_MEM &&
		    inst->op[1].u.mem.index != CG_REG_NONE && inst->op[1].u.mem.scale == 4)
			mem_indexed_count++;
	}
	CHECK_U64(shl_count, 0);
	CHECK_U64(add_count, 0);
	CHECK_U64(mem_indexed_count, 1);
	cg_func_free(&fx.func);
	zc_arena_free(&fx.arena);
	ir_module_free(&fx.module);

	/* 2. Scales 2, 8 (swapped mul), and 1 shared across load + store. */
	zc_diag_init(&fx.diag, "test_x64_isel", stderr);
	zc_arena_init(&fx.arena, 0);
	ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
	CHECK_I64(ir_parse(scales_and_variants_ir, strlen(scales_and_variants_ir), "scales.ir", &fx.module), 0);
	fx.ir = fixture_function(&fx, "scales");
	fx.ir->passes = IR_PASS_ADDRESS;
	cg_func_init(&fx.func, &fx.arena, "scales");
	CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
	CHECK_I64(cg_verify(&fx.func, &x64_cg_target_ops, 0, &fx.diag), 0);
	zc_buf_init(&text);
	print_function(&text, &fx.module, &fx.func);
	CHECK(strstr((const char *)text.data, "*2+2].2") != NULL);
	CHECK(strstr((const char *)text.data, "*8+8].8") != NULL);
	CHECK(strstr((const char *)text.data, "*1+1].1") != NULL);
	CHECK(strstr((const char *)text.data, "*1+2].1") != NULL);
	zc_buf_free(&text);
	cg_func_free(&fx.func);
	zc_arena_free(&fx.arena);
	ir_module_free(&fx.module);

	/* 3. Slotaddr as base with index keeps LEA of slot into a register. */
	zc_diag_init(&fx.diag, "test_x64_isel", stderr);
	zc_arena_init(&fx.arena, 0);
	ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
	CHECK_I64(ir_parse(slot_base_ir, strlen(slot_base_ir), "slot.ir", &fx.module), 0);
	fx.ir = fixture_function(&fx, "slot_base");
	fx.ir->passes = IR_PASS_ADDRESS;
	cg_func_init(&fx.func, &fx.arena, "slot_base");
	CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
	CHECK_I64(cg_verify(&fx.func, &x64_cg_target_ops, 0, &fx.diag), 0);
	block = cg_block_at(&fx.func, 1);
	lea_slot_count = 0;
	mem_indexed_count = 0;
	for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
		inst = cg_inst_at(block, inst_number);
		if (inst->opcode == X64_LEA && inst->op[1].kind == CG_OPD_MEM && inst->op[1].u.mem.slot >= 0)
			lea_slot_count++;
		if (inst->opcode == X64_MOV && inst->op[1].kind == CG_OPD_MEM &&
		    inst->op[1].u.mem.slot < 0 && inst->op[1].u.mem.index != CG_REG_NONE)
			mem_indexed_count++;
	}
	CHECK_U64(lea_slot_count, 1);
	CHECK_U64(mem_indexed_count, 1);
	cg_func_free(&fx.func);
	zc_arena_free(&fx.arena);
	ir_module_free(&fx.module);

	/* 4. Negative cases: F80, multi-def, cross-block, stored value, mixed address+store use, redef of b, and redef of i between shift and add (falls back to scale 1). */
	cases[0] = f80_ir;
	names[0] = "f80_no_fold";
	cases[1] = multi_def_a_ir;
	names[1] = "multi_def";
	cases[2] = cross_block_a_ir;
	names[2] = "cross_block";
	cases[3] = stored_val_a_ir;
	names[3] = "stored_val";
	cases[4] = mixed_addr_and_store_ir;
	names[4] = "mixed_use";
	cases[5] = redef_b_ir;
	names[5] = "redef_b";
	cases[6] = redef_i_between_shift_and_add_ir;
	names[6] = "redef_i_shift";

	for (idx = 0; idx < 7; idx++) {
		zc_diag_init(&fx.diag, "test_x64_isel", stderr);
		zc_arena_init(&fx.arena, 0);
		ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
		CHECK_I64(ir_parse(cases[idx], strlen(cases[idx]), "neg.ir", &fx.module), 0);
		fx.ir = fixture_function(&fx, names[idx]);
		fx.ir->passes = IR_PASS_ADDRESS;
		cg_func_init(&fx.func, &fx.arena, names[idx]);
		CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
		CHECK_I64(cg_verify(&fx.func, &x64_cg_target_ops, 0, &fx.diag), 0);
		mem_indexed_count = 0;
		shl_count = 0;
		for (block_number = 0; block_number < cg_block_count(&fx.func); block_number++) {
			block = cg_block_at(&fx.func, block_number);
			for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode == X64_SHL)
					shl_count++;
				if (inst->op[0].kind == CG_OPD_MEM && inst->op[0].u.mem.index != CG_REG_NONE)
					mem_indexed_count++;
				if (inst->op[1].kind == CG_OPD_MEM && inst->op[1].u.mem.index != CG_REG_NONE)
					mem_indexed_count++;
			}
		}
		if (idx < 6) {
			CHECK_U64(mem_indexed_count, 0);
		} else {
			/* redef_i_shift keeps the SHL and folds the ADD with scale 1. */
			CHECK_U64(shl_count, 1);
			CHECK_U64(mem_indexed_count, 1);
		}
		cg_func_free(&fx.func);
		zc_arena_free(&fx.arena);
		ir_module_free(&fx.module);
	}
}

/* Checks x86_64 load folding into consumers and cmp $0 -> test rewriting. */
static void
test_lower_fold_load(void)
{
	static const char x_plus_pi_ir[] =
	    "func $x_plus_pi global (i32 v1, i64 v2, i64 v3) -> i32 {\n"
	    "b0:\n"
	    "  v4 = shl.i64 v3, 2\n"
	    "  v5 = add.i64 v2, v4\n"
	    "  v6 = load.i32 [v5+0] align 4\n"
	    "  v7 = add.i32 v1, v6\n"
	    "  ret v7\n"
	    "}\n";
	static const char alu_and_cmp_ir[] =
	    "func $alu_cmp global (i64 v1, i32 v2, i8 v3) -> i32 {\n"
	    "b0:\n"
	    "  v4 = load.i32 [v1+0] align 4\n"
	    "  v5 = sub.i32 v2, v4\n"
	    "  v6 = load.i32 [v1+4] align 4\n"
	    "  v7 = add.i32 v6, v5\n"
	    "  v8 = load.i32 [v1+8] align 4\n"
	    "  v9 = mul.i32 v7, v8\n"
	    "  v10 = load.i8 [v1+12] align 1\n"
	    "  v11 = icmp.eq.i8 v10, v3\n"
	    "  v12 = load.i8 [v1+13] align 1\n"
	    "  v13 = icmp.slt.i8 v3, v12\n"
	    "  v14 = add.i32 v11, v13\n"
	    "  v15 = add.i32 v9, v14\n"
	    "  ret v15\n"
	    "}\n";
	static const char fp_arith_ir[] =
	    "func $fp_fold global (i64 v1, f32 v2, f64 v3) -> f64 {\n"
	    "b0:\n"
	    "  v4 = load.f32 [v1+0] align 4\n"
	    "  v5 = fadd.f32 v4, v2\n"
	    "  v6 = load.f64 [v1+8] align 8\n"
	    "  v7 = fdiv.f64 v3, v6\n"
	    "  v8 = fpext.f64.f32 v5\n"
	    "  v9 = fadd.f64 v7, v8\n"
	    "  ret v9\n"
	    "}\n";
	static const char cmp_zero_ir[] =
	    "func $cmp_zero global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = icmp.eq.i32 v1, 0\n"
	    "  cbr v2, b1, b2\n"
	    "b1:\n"
	    "  ret 1\n"
	    "b2:\n"
	    "  ret 0\n"
	    "}\n";
	static const char neg_volatile_ir[] =
	    "func $neg_vol global (i64 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = load.i32 [v1+0] align 4 !volatile\n"
	    "  v4 = add.i32 v2, v3\n"
	    "  ret v4\n"
	    "}\n";
	static const char neg_store_between_ir[] =
	    "func $neg_store global (i64 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  store.i32 [v1+4], v2 align 4\n"
	    "  v4 = add.i32 v2, v3\n"
	    "  ret v4\n"
	    "}\n";
	static const char neg_addr_redef_ir[] =
	    "func $neg_addr_redef global (i64 v1, i32 v2, i64 v9) -> i32 {\n"
	    "b0:\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  v1 = copy.i64 v9\n"
	    "  v4 = add.i32 v2, v3\n"
	    "  ret v4\n"
	    "}\n";
	static const char neg_result_clobbers_addr_ir[] =
	    "func $neg_res_addr global (i64 v1, i64 v2, i64 v3) -> i64 {\n"
	    "b0:\n"
	    "  v4 = shl.i64 v3, 3\n"
	    "  v5 = add.i64 v2, v4\n"
	    "  v6 = load.i64 [v5+0] align 8\n"
	    "  v3 = add.i64 v1, v6\n"
	    "  ret v3\n"
	    "}\n";
	static const char neg_sub_left_ir[] =
	    "func $neg_sub_left global (i64 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  v4 = sub.i32 v3, v2\n"
	    "  ret v4\n"
	    "}\n";
	static const char neg_two_loads_ir[] =
	    "func $neg_two_loads global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  v3 = load.i32 [v1+4] align 4\n"
	    "  v4 = add.i32 v2, v3\n"
	    "  ret v4\n"
	    "}\n";
	static const char neg_load_base_for_mem_form_ir[] =
	    "func $neg_load_base global (i64 v1, i64 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = load.i64 [v1+8] align 8\n"
	    "  v4 = load.i32 [v1+0] align 4\n"
	    "  v5 = sext.i64.i32 v4\n"
	    "  v6 = mul.i64 v5, 8\n"
	    "  v7 = add.i64 v6, v3\n"
	    "  store.i64 [v7+0], v2 align 8\n"
	    "  ret 0\n"
	    "}\n";
	static const char neg_mem_form_extra_use_ir[] =
	    "func $neg_extra_use global (i64 v1, i64 v2, i64 v3) -> i64 {\n"
	    "b0:\n"
	    "  v4 = load.i64 [v1+8] align 8\n"
	    "  v5 = add.i64 v2, v4\n"
	    "  v6 = load.i32 [v5+0] align 4\n"
	    "  v7 = load.i32 [v5+4] align 4\n"
	    "  v8 = add.i64 v3, v4\n"
	    "  v9 = add.i32 v6, v7\n"
	    "  v10 = sext.i64.i32 v9\n"
	    "  v11 = add.i64 v8, v10\n"
	    "  ret v11\n"
	    "}\n";
	static const char neg_mem_form_extra_use_before_ir[] =
	    "func $neg_extra_before global (i64 v1, i64 v2, i64 v3) -> i64 {\n"
	    "b0:\n"
	    "  v4 = load.i64 [v1+8] align 8\n"
	    "  v8 = add.i64 v3, v4\n"
	    "  v5 = add.i64 v2, v4\n"
	    "  v6 = load.i32 [v5+0] align 4\n"
	    "  v9 = sext.i64.i32 v6\n"
	    "  v10 = add.i64 v8, v9\n"
	    "  ret v10\n"
	    "}\n";
	struct fixture fx;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned add_mem_count;
	unsigned sub_mem_count;
	unsigned mul_mem_count;
	unsigned cmp_mem_count;
	unsigned addss_mem_count;
	unsigned divsd_mem_count;
	unsigned test_count;
	unsigned cmp_count;
	const char *neg_cases[9];
	const char *neg_names[9];
	size_t idx;

	/* 1. x += p[i] folds both address and load into ADD reg, [base+index*4]. */
	zc_diag_init(&fx.diag, "test_x64_isel", stderr);
	zc_arena_init(&fx.arena, 0);
	ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
	CHECK_I64(ir_parse(x_plus_pi_ir, strlen(x_plus_pi_ir), "fold.ir", &fx.module), 0);
	fx.ir = fixture_function(&fx, "x_plus_pi");
	fx.ir->passes = IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD;
	cg_func_init(&fx.func, &fx.arena, "x_plus_pi");
	CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
	CHECK_I64(cg_verify(&fx.func, &x64_cg_target_ops, 0, &fx.diag), 0);
	block = cg_block_at(&fx.func, 1);
	add_mem_count = 0;
	for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
		inst = cg_inst_at(block, inst_number);
		if (inst->opcode == X64_ADD && inst->op[1].kind == CG_OPD_MEM &&
		    inst->op[1].u.mem.index != CG_REG_NONE && inst->op[1].u.mem.scale == 4)
			add_mem_count++;
	}
	CHECK_U64(add_mem_count, 1);
	cg_func_free(&fx.func);
	zc_arena_free(&fx.arena);
	ir_module_free(&fx.module);

	/* 2. Integer ALU ops (sub, swapped add, imul2) and both-side I8 comparisons. */
	zc_diag_init(&fx.diag, "test_x64_isel", stderr);
	zc_arena_init(&fx.arena, 0);
	ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
	CHECK_I64(ir_parse(alu_and_cmp_ir, strlen(alu_and_cmp_ir), "alu.ir", &fx.module), 0);
	fx.ir = fixture_function(&fx, "alu_cmp");
	fx.ir->passes = IR_PASS_FOLD_LOAD;
	cg_func_init(&fx.func, &fx.arena, "alu_cmp");
	CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
	CHECK_I64(cg_verify(&fx.func, &x64_cg_target_ops, 0, &fx.diag), 0);
	block = cg_block_at(&fx.func, 1);
	sub_mem_count = 0;
	add_mem_count = 0;
	mul_mem_count = 0;
	cmp_mem_count = 0;
	for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
		inst = cg_inst_at(block, inst_number);
		if (inst->opcode == X64_SUB && inst->op[1].kind == CG_OPD_MEM)
			sub_mem_count++;
		if (inst->opcode == X64_ADD && inst->op[1].kind == CG_OPD_MEM)
			add_mem_count++;
		if (inst->opcode == X64_IMUL2 && inst->op[1].kind == CG_OPD_MEM)
			mul_mem_count++;
		if (inst->opcode == X64_CMP &&
		    (inst->op[0].kind == CG_OPD_MEM || inst->op[1].kind == CG_OPD_MEM))
			cmp_mem_count++;
	}
	CHECK_U64(sub_mem_count, 1);
	CHECK_U64(add_mem_count, 1);
	CHECK_U64(mul_mem_count, 1);
	CHECK_U64(cmp_mem_count, 2);
	cg_func_free(&fx.func);
	zc_arena_free(&fx.arena);
	ir_module_free(&fx.module);

	/* 3. SSE F32/F64 binary arithmetic folds loads. */
	zc_diag_init(&fx.diag, "test_x64_isel", stderr);
	zc_arena_init(&fx.arena, 0);
	ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
	CHECK_I64(ir_parse(fp_arith_ir, strlen(fp_arith_ir), "fp.ir", &fx.module), 0);
	fx.ir = fixture_function(&fx, "fp_fold");
	fx.ir->passes = IR_PASS_FOLD_LOAD;
	cg_func_init(&fx.func, &fx.arena, "fp_fold");
	CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
	CHECK_I64(cg_verify(&fx.func, &x64_cg_target_ops, 0, &fx.diag), 0);
	block = cg_block_at(&fx.func, 1);
	addss_mem_count = 0;
	divsd_mem_count = 0;
	for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
		inst = cg_inst_at(block, inst_number);
		if (inst->opcode == X64_ADDSS && inst->op[1].kind == CG_OPD_MEM)
			addss_mem_count++;
		if (inst->opcode == X64_DIVSD && inst->op[1].kind == CG_OPD_MEM)
			divsd_mem_count++;
	}
	CHECK_U64(addss_mem_count, 1);
	CHECK_U64(divsd_mem_count, 1);
	cg_func_free(&fx.func);
	zc_arena_free(&fx.arena);
	ir_module_free(&fx.module);

	/* 4. cmp $0, r -> test r, r only when IR_PASS_FOLD_LOAD is active. */
	zc_diag_init(&fx.diag, "test_x64_isel", stderr);
	zc_arena_init(&fx.arena, 0);
	ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
	CHECK_I64(ir_parse(cmp_zero_ir, strlen(cmp_zero_ir), "cmpz.ir", &fx.module), 0);
	fx.ir = fixture_function(&fx, "cmp_zero");
	fx.ir->passes = 0;
	cg_func_init(&fx.func, &fx.arena, "cmp_zero");
	CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
	block = cg_block_at(&fx.func, 1);
	test_count = 0;
	cmp_count = 0;
	for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
		inst = cg_inst_at(block, inst_number);
		if (inst->opcode == X64_TEST)
			test_count++;
		if (inst->opcode == X64_CMP)
			cmp_count++;
	}
	CHECK_U64(test_count, 0);
	CHECK_U64(cmp_count, 1);
	cg_func_free(&fx.func);
	zc_arena_free(&fx.arena);
	ir_module_free(&fx.module);

	zc_diag_init(&fx.diag, "test_x64_isel", stderr);
	zc_arena_init(&fx.arena, 0);
	ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
	CHECK_I64(ir_parse(cmp_zero_ir, strlen(cmp_zero_ir), "cmpz.ir", &fx.module), 0);
	fx.ir = fixture_function(&fx, "cmp_zero");
	fx.ir->passes = IR_PASS_FOLD_LOAD;
	cg_func_init(&fx.func, &fx.arena, "cmp_zero");
	CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
	CHECK_I64(cg_verify(&fx.func, &x64_cg_target_ops, 0, &fx.diag), 0);
	block = cg_block_at(&fx.func, 1);
	test_count = 0;
	cmp_count = 0;
	for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
		inst = cg_inst_at(block, inst_number);
		if (inst->opcode == X64_TEST)
			test_count++;
		if (inst->opcode == X64_CMP)
			cmp_count++;
	}
	CHECK_U64(test_count, 1);
	CHECK_U64(cmp_count, 0);
	cg_func_free(&fx.func);
	zc_arena_free(&fx.arena);
	ir_module_free(&fx.module);

	/* 5. Negative cases: volatile, intervening store, address redefinition, result clobbers address, non-commutative left, two loads. */
	neg_cases[0] = neg_volatile_ir;
	neg_names[0] = "neg_vol";
	neg_cases[1] = neg_store_between_ir;
	neg_names[1] = "neg_store";
	neg_cases[2] = neg_addr_redef_ir;
	neg_names[2] = "neg_addr_redef";
	neg_cases[3] = neg_result_clobbers_addr_ir;
	neg_names[3] = "neg_res_addr";
	neg_cases[4] = neg_sub_left_ir;
	neg_names[4] = "neg_sub_left";
	neg_cases[5] = neg_two_loads_ir;
	neg_names[5] = "neg_two_loads";
	neg_cases[6] = neg_load_base_for_mem_form_ir;
	neg_names[6] = "neg_load_base";
	neg_cases[7] = neg_mem_form_extra_use_ir;
	neg_names[7] = "neg_extra_use";
	neg_cases[8] = neg_mem_form_extra_use_before_ir;
	neg_names[8] = "neg_extra_before";

	for (idx = 0; idx < 9; idx++) {
		zc_diag_init(&fx.diag, "test_x64_isel", stderr);
		zc_arena_init(&fx.arena, 0);
		ir_module_init(&fx.module, &zc_target_x86_64, &fx.diag);
		CHECK_I64(ir_parse(neg_cases[idx], strlen(neg_cases[idx]), "neg_fold.ir", &fx.module), 0);
		fx.ir = fixture_function(&fx, neg_names[idx]);
		fx.ir->passes = IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD;
		cg_func_init(&fx.func, &fx.arena, neg_names[idx]);
		CHECK_I64(x64_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag), 0);
		CHECK_I64(cg_verify(&fx.func, &x64_cg_target_ops, 0, &fx.diag), 0);
		add_mem_count = 0;
		sub_mem_count = 0;
		for (block_number = 0; block_number < cg_block_count(&fx.func); block_number++) {
			block = cg_block_at(&fx.func, block_number);
			for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode == X64_ADD && inst->op[1].kind == CG_OPD_MEM)
					add_mem_count++;
				if (inst->opcode == X64_SUB && inst->op[1].kind == CG_OPD_MEM)
					sub_mem_count++;
				if ((inst->opcode == X64_ADD || inst->opcode == X64_SUB) &&
				    inst->op[0].kind == CG_OPD_MEM && inst->op[1].kind == CG_OPD_MEM)
					add_mem_count += 100;
			}
		}
		if (idx < 5 || idx == 6 || idx == 8) {
			CHECK_U64(add_mem_count, 0);
			CHECK_U64(sub_mem_count, 0);
		} else {
			/* At most one load folds into add; never two memory operands. */
			CHECK_U64(add_mem_count, 1);
		}
		if (idx >= 6) {
			/* Base/index load must stay emitted alongside the indexed accesses. */
			block = cg_block_at(&fx.func, 1);
			cmp_mem_count = 0;
			for (inst_number = 0; inst_number < cg_inst_count(block); inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode == X64_MOV && inst->op[0].kind == CG_OPD_REG &&
				    inst->op[1].kind == CG_OPD_MEM && inst->op[1].u.mem.disp == 8)
					cmp_mem_count++;
			}
			CHECK_U64(cmp_mem_count, 1);
		}
		cg_func_free(&fx.func);
		zc_arena_free(&fx.arena);
		ir_module_free(&fx.module);
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs first, so that no lowering has filled the call tables yet. */
	test_operand_info_before_lower();

	/* Runs the tests in the order they are written. */
	test_lower_add_i32();
	test_lower_mul_i8();
	test_lower_sdiv_i64();
	test_lower_udiv_i16();
	test_lower_shift_variable();
	test_lower_icmp_fused_branch();
	test_lower_icmp_value();
	test_lower_icmp_immediate_left();
	test_lower_const_zero_def_only();
	test_lower_immediate_widths();
	test_lower_sext_zext_trunc();
	test_lower_load_store_sizes();
	test_lower_global_local_vs_got();
	test_lower_call_direct_plt();
	test_lower_call_indirect();
	test_lower_call_varargs_al();
	test_lower_call_narrow_ext();
	test_lower_return_narrow_ext();
	test_lower_call_struct_args();
	test_lower_call_ms_overaligned();
	test_lower_param_struct_regs();
	test_lower_overaligned_slot();
	test_lower_return_struct_memory();
	test_lower_return_struct_regs();
	test_lower_return_struct_long_double();
	test_lower_call_unused_f80_result();
	test_lower_varargs_entry_no_branch();
	test_lower_switch_table();
	test_lower_switch_chain();
	test_lower_memcpy_inline_and_call();
	test_lower_alloca();
	test_lower_vastart_vaarg_int();
	test_lower_vastart_general_regs_only();
	test_operand_info_every_opcode();
	test_successors();
	test_register_classes();
	test_lower_allocates_with_target_tables();
	test_lower_floating_operations();
	test_lower_c17_operations();
	test_lower_frameaddr();
	test_lower_retaddr();
	test_lower_mulh();
	test_lower_asm();
	test_lower_wide_copy();
	test_lower_drop_extend();
	test_lower_load_extend_fusion();
	test_lower_address_mem_form();
	test_lower_fold_load();
	/* Prints the summary line the test runner reads. */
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
			"0: MOV v0.4, %rdi.4",
			"0: MOV v1.4, %rsi.4",
			"0: MOV v2.8, %rdx.8",
			"0: JMP b1",
			"1: MOV v3.8, v0.8",
			"1: ROL v3.4, $7",
			"1: MOV %rcx.8, v1.8",
			"1: MOV v4.8, v3.8",
			"1: ROL v4.4, %rcx.1",
			"1: ZEXT32 v5.4, v4.4",
			"1: MOV v6.8, v2.8",
			"1: ROL v6.8, $25",
			"1: MOV v7.8, v5.8",
			"1: ADD v7.8, v6.8",
			"1: MOV %rax.8, v7.8",
			"1: RET mask=1",
			NULL
		};

		expect_function("rotate left", rotl_ir, "rot", -1, rotl_expected);
	}
	test_every_ir_opcode_covered();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_isel");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
