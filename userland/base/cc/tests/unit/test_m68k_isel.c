/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of m68k instruction selection and of the 64-bit register pairs.
 *
 * Every function is written as IR text, lowered, and its machine code is
 * printed one instruction per line as "block: OPCODE operands" and compared
 * with a text written by hand from the selection rules: operands are
 * written source first and destination last; "vN" is virtual register N (the
 * halves of the 64-bit registers of the IR function come first, then the
 * other registers of the IR function in order, then the temporaries the
 * selection makes), "%name" a physical register, ".N" the width of the
 * access in bytes, "sN" a frame slot and "$name" a symbol.
 *
 * The semantic tests at the end run the lowered form of many functions on a
 * small machine that follows the instruction set manual, and compare the
 * result with what C computes.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/* The names of the MIR opcodes, indexed by the opcode. */
static const char *const opcode_names[M68K_OP_LIMIT] = {
	"?",
	"MOVE", "MOVEQ", "MOVEA", "LEA", "PEA", "CLR",
	"ADD", "ADDX", "SUB", "SUBX", "AND", "OR", "EOR", "NOT", "NEG", "NEGX",
	"MULS", "MULU", "DIVS", "DIVU", "DIVSL", "DIVUL",
	"LSL", "LSR", "ASR", "EXT", "EXTB", "SWAP",
	"CMP", "CMPA", "TST", "SCC",
	"BCC", "BRA", "JMP_TABLE", "JT_TARGET", "BSR", "JSR", "RTS",
	"LINK", "UNLK", "MOVEM", "ALLOCA_ADDR", "SP_ADJUST",
	"FMOVE", "FARITH", "FNEG", "FCMP", "FBCC", "FSCC", "FMOVE_FPCR",
	"CAS",
	"ILLEGAL"
};

/* The names of the physical registers, indexed by the register number of the target. */
static const char *const register_names[M68K_REG_LIMIT] = {
	"?",
	"d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7",
	"a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7",
	"fp0", "fp1", "fp2", "fp3", "fp4", "fp5", "fp6", "fp7",
	"fpcr", "pc"
};

/* The names of the condition codes, indexed by the code. */
static const char *const condition_names[16] = {
	"T", "F", "HI", "LS", "CC", "CS", "NE", "EQ", "VC", "VS", "PL", "MI", "GE", "LT", "GT", "LE"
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
	FILE *log;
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

	operand = &inst->op[position];

	/* The condition of a branch or a set, the mask of a return and the facts a call carries are not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == M68K_BCC && position == 0) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == M68K_SCC && position == 0) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == M68K_RTS) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == M68K_JSR && position == 1) {
		zc_buf_printf(out, "{stack=%ld}", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == M68K_JSR && position == 2) {
		zc_buf_printf(out, "{hidden=%ld}", (long)operand->u.imm);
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
		} else if (operand->u.mem.base == CG_REG_NONE && operand->u.mem.ref == CG_REF_TLS_LE) {
			/* The call that reads the thread pointer names a function no symbol stands for. */
			zc_buf_puts(out, "read_tp");
		} else {
			print_register(out, operand->u.mem.base);
		}

		/* An index and a scale other than one are part of the address. */
		if (operand->u.mem.index != CG_REG_NONE) {
			zc_buf_putc(out, '+');
			print_register(out, operand->u.mem.index);
			zc_buf_printf(out, "*%u", operand->u.mem.scale);
		} else if (operand->u.mem.scale != 1) {
			zc_buf_printf(out, "{scale %u}", operand->u.mem.scale);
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
		else if (operand->u.sym.ref == CG_REF_TLS_LE)
			reference = "tls_le";

		zc_buf_printf(out, "$%s%+ld %s", symbol->name, (long)operand->u.sym.addend, reference);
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

/* Copies the diagnostics of a fixture to the output, so that a failure says why. */
static void
show_log(
	FILE *log)
{
	char line[512];

	/* The log is read from its start; the diagnostics keep writing to its end afterwards. */
	fflush(log);
	rewind(log);
	while (fgets(line, (int)sizeof(line), log) != NULL)
		printf("  log: %s", line);

	fseek(log, 0, SEEK_END);
}

/* Parses IR text into a fresh module of the m68k target (software floating point when soft is set); the lines end with NULL. */
static void
fixture_parse(
	struct fixture *fx,
	const char *const *lines,
	int soft)
{
	struct zc_buf text;
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	fx->log = tmpfile();
	zc_diag_init(&fx->diag, "test_m68k_isel", fx->log);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_m68k, &fx->diag);
	fx->module.features = zc_target_m68k.default_features & ~ZC_FEAT_SOFT_FLOAT;
	if (soft)
		fx->module.features |= ZC_FEAT_SOFT_FLOAT;

	/* Reads the text. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	status = ir_parse((const char *)text.data, text.length, "case.ir", &fx->module);
	zc_buf_free(&text);
	CHECK_I64(status, 0);
	if (status == 0)
		fx->parsed = 1;
	else
		show_log(fx->log);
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
	status = m68k_lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(fx->log);
		return;
	}

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, &m68k_cg_target_ops);
	status = cg_verify(&fx->func, &m68k_cg_target_ops, 0, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		show_log(fx->log);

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
	if (fx->log != NULL)
		fclose(fx->log);
}

/* Lowers a function and compares its machine code with the expected lines; soft chooses software floating point. */
static void
expect_function_with(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	int soft,
	int lower,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	int status;

	/* Reads the module, and runs the lowering of runtime operations when the case wants it. */
	fixture_parse(&fx, ir_lines, soft);
	if (fx.parsed && lower) {
		status = ir_lower_run(&fx.module);
		CHECK_I64(status, 0);
		if (status != 0)
			fx.parsed = 0;
	}

	/* Lowers the function. */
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

/* Lowers a function that must be refused, and checks that the diagnostics hold the given words. */
static void
expect_refusal(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	int soft,
	const char *words)
{
	struct fixture fx;
	char line[512];
	int status;
	int found;

	/* Reads the module. */
	fixture_parse(&fx, ir_lines, soft);
	if (!fx.parsed) {
		fixture_close(&fx);
		return;
	}

	/* Lowers the function: it must fail. */
	fx.ir = fixture_function(&fx, function);
	if (fx.ir == NULL) {
		fixture_close(&fx);
		return;
	}

	cg_func_init(&fx.func, &fx.arena, function);
	status = m68k_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
	CHECK_I64(status, -1);
	fx.lowered = 1;

	/* The report names what is wrong. */
	found = 0;
	rewind(fx.log);
	while (fgets(line, (int)sizeof(line), fx.log) != NULL) {
		if (strstr(line, words) != NULL)
			found = 1;
	}

	CHECK(found);
	if (!found)
		printf("  in case %s: no diagnostic holds \"%s\"\n", name, words);

	fixture_close(&fx);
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

	m68k_operand_info(inst, info);
}

/* Sets the extension of every argument of the first call of a function, and the extension of its result. */
static void
set_extensions(
	struct fixture *fx,
	const char *function,
	const enum ir_ext *arguments,
	unsigned argument_count,
	enum ir_ext result)
{
	struct ir_func *func;
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_inst *call_inst;
	unsigned inst_count;
	unsigned number;

	/* The function whose result is widened. */
	func = fixture_function(fx, function);
	if (func == NULL)
		return;

	func->ret_ext = result;

	/* The first call of the entry block. */
	block = ir_block_at(func, 0);
	inst_count = ir_inst_count(block);
	call_inst = NULL;
	for (number = 0;
	     number < inst_count && call_inst == NULL;
	     number++) {
		inst = ir_inst_at(block, number);
		if (inst->op == IR_CALL)
			call_inst = inst;
	}

	/* Its arguments are widened as the caller says. */
	if (call_inst == NULL)
		return;

	for (number = 0;
	     number < argument_count;
	     number++)
		call_inst->call->args[number].ext = arguments[number];
}

/* Checks lower integer binary: two-address arithmetic on a copy of the first operand, with constants as immediates. */
static void
test_lower_integer_binary(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = add.i32 v1, v2",
		"  v4 = sub.i32 v3, 5",
		"  v5 = and.i32 v4, v2",
		"  v6 = or.i32 v5, 0x1000",
		"  v7 = xor.i32 v6, v1",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVE v0.4, v2.4",
		"1: ADD v1.4, v2.4",
		"1: MOVE v2.4, v3.4",
		"1: SUB $5, v3.4",
		"1: MOVE v3.4, v4.4",
		"1: AND v1.4, v4.4",
		"1: MOVE v4.4, v5.4",
		"1: OR $4096, v5.4",
		"1: MOVE v5.4, v6.4",
		"1: EOR v0.4, v6.4",
		"1: MOVE v6.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const aliasing_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v2 = sub.i32 v1, v2",
		"  v1 = add.i32 v1, v2",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const aliasing_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVE v0.4, v2.4",
		"1: SUB v1.4, v2.4",
		"1: MOVE v2.4, v1.4",
		"1: ADD v1.4, v0.4",
		"1: MOVE v0.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("binary", ir, "f", 0, 0, expected);
	expect_function_with("aliasing", aliasing_ir, "f", 0, 0, aliasing_expected);
}

/* Checks lower multiply and division: a signed multiply gives the low word of any product; a quotient is two-address and a remainder comes out in d1. */
static void
test_lower_multiply_division(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = mul.i32 v1, v2",
		"  v4 = mul.i32 v3, 7",
		"  v5 = sdiv.i32 v4, v2",
		"  v6 = udiv.i32 v5, 3",
		"  v7 = srem.i32 v6, v1",
		"  v8 = urem.i32 v7, 10",
		"  ret v8",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVE v0.4, v2.4",
		"1: MULS v1.4, v2.4",
		"1: MOVE v2.4, v3.4",
		"1: MULS $7, v3.4",
		"1: MOVE v3.4, v4.4",
		"1: DIVS v1.4, v4.4",
		"1: MOVE v4.4, v5.4",
		"1: DIVU $3, v5.4",
		"1: MOVE v5.4, v8.4",
		"1: DIVSL v0.4, %d1.4, v8.4",
		"1: MOVE %d1.4, v6.4",
		"1: MOVE v6.4, v9.4",
		"1: DIVUL $10, %d1.4, v9.4",
		"1: MOVE %d1.4, v7.4",
		"1: MOVE v7.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("multiply and division", ir, "f", 0, 0, expected);
}

/* Checks lower shift: an immediate count up to 8 is part of the instruction, a larger one is made in a register, a variable one is read from a register. */
static void
test_lower_shift(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = shl.i32 v1, 3",
		"  v4 = lshr.i32 v3, 12",
		"  v5 = ashr.i32 v4, v2",
		"  v6 = shl.i32 v5, 0",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVE v0.4, v2.4",
		"1: LSL $3, v2.4",
		"1: MOVE v2.4, v3.4",
		"1: MOVEQ $12, v6.4",
		"1: LSR v6.4, v3.4",
		"1: MOVE v3.4, v4.4",
		"1: ASR v1.4, v4.4",
		"1: MOVE v4.4, v5.4",
		"1: MOVE v5.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const narrow_ir[] = {
		"func $f global (i8 v1, i8 v2) -> i8 {",
		"b0:",
		"  v3 = lshr.i8 v1, 2",
		"  v4 = ashr.i8 v1, v2",
		"  v5 = sdiv.i8 v1, v2",
		"  v6 = shl.i8 v1, v2",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MOVE [%a6+11].1, v0.1",
		"0: MOVE [%a6+15].1, v1.1",
		"0: BRA b1",
		"1: MOVE v0.4, v6.4",
		"1: AND $255, v6.4",
		"1: MOVE v6.4, v2.4",
		"1: LSR $2, v2.4",
		"1: MOVE v0.4, v7.4",
		"1: EXTB v7.4",
		"1: MOVE v1.4, v8.4",
		"1: AND $255, v8.4",
		"1: MOVE v7.4, v3.4",
		"1: ASR v8.4, v3.4",
		"1: MOVE v0.4, v9.4",
		"1: EXTB v9.4",
		"1: MOVE v1.4, v10.4",
		"1: EXTB v10.4",
		"1: MOVE v9.4, v4.4",
		"1: DIVS v10.4, v4.4",
		"1: MOVE v1.4, v11.4",
		"1: AND $255, v11.4",
		"1: MOVE v0.4, v5.4",
		"1: LSL v11.4, v5.4",
		"1: MOVE v5.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const count_in_result_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v2 = shl.i32 v1, v2",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const count_in_result_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVE v1.4, v2.4",
		"1: MOVE v0.4, v1.4",
		"1: LSL v2.4, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("shift", ir, "f", 0, 0, expected);
	expect_function_with("narrow shift and division", narrow_ir, "f", 0, 0, narrow_expected);
	expect_function_with("count in the result", count_in_result_ir, "f", 0, 0, count_in_result_expected);
}

/* Checks lower icmp: a comparison is a compare as wide as its operands, a test against zero, and a byte set from the flags. */
static void
test_lower_icmp(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i32 v1, v2",
		"  v4 = icmp.ult.i32 v1, 100",
		"  v5 = icmp.eq.i32 v2, 0",
		"  v6 = add.i32 v3, v4",
		"  v7 = add.i32 v6, v5",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: CMP v1.4, v0.4",
		"1: SCC LT, v2.1",
		"1: AND $1, v2.4",
		"1: CMP $100, v0.4",
		"1: SCC CS, v3.1",
		"1: AND $1, v3.4",
		"1: TST v1.4",
		"1: SCC EQ, v4.1",
		"1: AND $1, v4.4",
		"1: MOVE v2.4, v5.4",
		"1: ADD v3.4, v5.4",
		"1: MOVE v5.4, v6.4",
		"1: ADD v4.4, v6.4",
		"1: MOVE v6.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const narrow_ir[] = {
		"func $f global (i8 v1, i8 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i8 v1, v2",
		"  v4 = icmp.ult.i8 v1, 200",
		"  v5 = icmp.eq.i8 v1, 0",
		"  v6 = add.i32 v3, v4",
		"  v7 = add.i32 v6, v5",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MOVE [%a6+11].1, v0.1",
		"0: MOVE [%a6+15].1, v1.1",
		"0: BRA b1",
		"1: CMP v1.1, v0.1",
		"1: SCC LT, v2.1",
		"1: AND $1, v2.4",
		"1: CMP $-56, v0.1",
		"1: SCC CS, v3.1",
		"1: AND $1, v3.4",
		"1: TST v0.1",
		"1: SCC EQ, v4.1",
		"1: AND $1, v4.4",
		"1: MOVE v2.4, v5.4",
		"1: ADD v3.4, v5.4",
		"1: MOVE v5.4, v6.4",
		"1: ADD v4.4, v6.4",
		"1: MOVE v6.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const constant_first_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.sgt.i32 5, v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const constant_first_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVEQ $5, v2.4",
		"1: CMP v0.4, v2.4",
		"1: SCC GT, v1.1",
		"1: AND $1, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const fused_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.sge.i32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const fused_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: CMP v1.4, v0.4",
		"1: BCC GE, b2",
		"1: BRA b3",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const used_twice_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.ugt.i32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const used_twice_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: CMP v1.4, v0.4",
		"1: SCC HI, v2.1",
		"1: AND $1, v2.4",
		"1: TST v2.4",
		"1: BCC NE, b2",
		"1: BRA b3",
		"2: MOVE v2.4, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		NULL
	};

	expect_function_with("icmp", ir, "f", 0, 0, expected);
	expect_function_with("narrow icmp", narrow_ir, "f", 0, 0, narrow_expected);
	expect_function_with("constant first", constant_first_ir, "f", 0, 0, constant_first_expected);
	expect_function_with("fused", fused_ir, "f", 0, 0, fused_expected);
	expect_function_with("result used twice", used_twice_ir, "f", 0, 0, used_twice_expected);
}

/* Checks lower branch on value: a branch tests the register against zero, a constant condition goes one way, an unreachable block loops on itself. */
static void
test_lower_branch_on_value(void)
{
	static const char *const test_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  cbr v1, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const test_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: TST v0.4",
		"1: BCC NE, b2",
		"1: BRA b3",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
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
		"0: BRA b1",
		"1: BRA b2",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const unreachable_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  cbr v1, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  unreachable",
		"}",
		NULL
	};
	static const char *const unreachable_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: TST v0.4",
		"1: BCC NE, b2",
		"1: BRA b3",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: BRA b3",
		NULL
	};
	static const char *const not_a_comparison_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = add.i32 v1, 1",
		"  cbr v2, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const not_a_comparison_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVE v0.4, v1.4",
		"1: ADD $1, v1.4",
		"1: TST v1.4",
		"1: BCC NE, b2",
		"1: BRA b3",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		NULL
	};

	static const char *const jump_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  br b1",
		"b1:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const jump_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: BRA b2",
		"2: MOVE v0.4, %d0.4",
		"2: RTS mask=1",
		NULL
	};

	expect_function_with("test", test_ir, "f", 0, 0, test_expected);
	expect_function_with("jump", jump_ir, "f", 0, 0, jump_expected);
	expect_function_with("constant", constant_ir, "f", 0, 0, constant_expected);
	expect_function_with("unreachable", unreachable_ir, "f", 0, 0, unreachable_expected);
	expect_function_with("not a comparison", not_a_comparison_ir, "f", 0, 0, not_a_comparison_expected);
}

/* Checks lower conversions: sign extension, zero extension and truncation between integers of up to 32 bits. */
static void
test_lower_conversions(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i16 v2, i32 v3) -> i32 {",
		"b0:",
		"  v4 = sext.i32.i8 v1",
		"  v5 = sext.i32.i16 v2",
		"  v6 = zext.i32.i8 v1",
		"  v7 = zext.i32.i16 v2",
		"  v8 = trunc.i8.i32 v3",
		"  v9 = trunc.i16.i32 v3",
		"  v10 = sext.i16.i8 v1",
		"  v11 = zext.i32.i8 200",
		"  v12 = sext.i32.i8 200",
		"  v13 = add.i32 v4, v5",
		"  ret v13",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+11].1, v0.1",
		"0: MOVE [%a6+14].2, v1.2",
		"0: MOVE [%a6+16].4, v2.4",
		"0: BRA b1",
		"1: MOVE v0.4, v3.4",
		"1: EXTB v3.4",
		"1: MOVE v1.4, v4.4",
		"1: EXT v4.4",
		"1: MOVE v0.4, v5.4",
		"1: AND $255, v5.4",
		"1: MOVE v1.4, v6.4",
		"1: AND $65535, v6.4",
		"1: MOVE v2.4, v7.4",
		"1: MOVE v2.4, v8.4",
		"1: MOVE v0.4, v9.4",
		"1: EXTB v9.4",
		"1: MOVE $200, v10.4",
		"1: MOVEQ $-56, v11.4",
		"1: MOVE v3.4, v12.4",
		"1: ADD v4.4, v12.4",
		"1: MOVE v12.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("conversions", ir, "f", 0, 0, expected);
}

/* Checks lower load store sizes: a byte or a half moves in the low part of a register; a constant is stored as it is; a displacement past 16 bits is added to the base first. */
static void
test_lower_load_store_sizes(void)
{
	static const char *const sizes_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = load.i8 [v1+0] align 1",
		"  v3 = load.i16 [v1+2] align 2",
		"  v4 = load.i32 [v1+4] align 4",
		"  store.i8 [v1+16], 7 align 1",
		"  store.i8 [v1+17], v2 align 1",
		"  store.i16 [v1+18], v3 align 2",
		"  store.i16 [v1+20], 9 align 2",
		"  store.i32 [v1+24], v4 align 4",
		"  store.i32 [v1+28], 77 align 4",
		"  store.i32 [v1+40000], v4 align 4",
		"  store.i32 [v1-40000], v4 align 4",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const sizes_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v4.4",
		"1: MOVE [v4+0].1, v1.1",
		"1: MOVEA v0.4, v5.4",
		"1: MOVE [v5+2].2, v2.2",
		"1: MOVEA v0.4, v6.4",
		"1: MOVE [v6+4].4, v3.4",
		"1: MOVEA v0.4, v7.4",
		"1: MOVE $7, [v7+16].1",
		"1: MOVEA v0.4, v8.4",
		"1: MOVE v1.1, [v8+17].1",
		"1: MOVEA v0.4, v9.4",
		"1: MOVE v2.2, [v9+18].2",
		"1: MOVEA v0.4, v10.4",
		"1: MOVE $9, [v10+20].2",
		"1: MOVEA v0.4, v11.4",
		"1: MOVE v3.4, [v11+24].4",
		"1: MOVEA v0.4, v12.4",
		"1: MOVE $77, [v12+28].4",
		"1: MOVEA v0.4, v13.4",
		"1: MOVEA v13.4, v14.4",
		"1: ADD $40000, v14.4",
		"1: MOVE v3.4, [v14+0].4",
		"1: MOVEA v0.4, v15.4",
		"1: MOVEA v15.4, v16.4",
		"1: ADD $-40000, v16.4",
		"1: MOVE v3.4, [v16+0].4",
		"1: MOVE v3.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("sizes", sizes_ir, "f", 0, 0, sizes_expected);
}

/* Checks lower globals: the address of a symbol is a constant of the link: an immediate, and a direct memory operand when it is folded into its one use. */
static void
test_lower_globals(void)
{
	static const char *const symbols_ir[] = {
		"object $d size 16 align 4 global zero",
		"declare object $ext",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $d+4",
		"  v2 = globaladdr $ext+8",
		"  v3 = load.i32 [$d+0] align 4",
		"  v4 = load.i32 [$ext+0] align 4",
		"  v5 = copy.i32 $ext+16",
		"  store.i32 [v2+0], v5 align 4",
		"  v6 = add.i32 v1, v3",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const symbols_expected[] = {
		"0: BRA b1",
		"1: MOVE $d+4 pcrel, v0.4",
		"1: MOVE [$d+0 pcrel].4, v2.4",
		"1: MOVE [$ext+0 pcrel].4, v3.4",
		"1: MOVE $ext+16 pcrel, v4.4",
		"1: MOVE v4.4, [$ext+8 pcrel].4",
		"1: MOVE v0.4, v5.4",
		"1: ADD v2.4, v5.4",
		"1: MOVE v5.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const address_used_twice_ir[] = {
		"declare func $g",
		"func $f global () -> i32 {",
		"  slot s0 size 8 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  store.i32 [v1+0], 5 align 4",
		"  call.void $g(i32 v1)",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const address_used_twice_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v1.4",
		"1: MOVE v1.4, v0.4",
		"1: MOVEA v0.4, v2.4",
		"1: MOVE $5, [v2+0].4",
		"1: MOVE v0.4, [%a7+0].4",
		"1: JSR $g+0 call, {stack=4}, {hidden=0}",
		"1: MOVEQ $0, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const address_folded_ir[] = {
		"func $f global () -> i32 {",
		"  slot s0 size 8 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  store.i32 [v1+4], 5 align 4",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const address_folded_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v2.4",
		"1: MOVE v2.4, v0.4",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE $5, [v3+4].4",
		"1: MOVEA v0.4, v4.4",
		"1: MOVE [v4+4].4, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const slot_folded_ir[] = {
		"func $f global () -> i32 {",
		"  slot s0 size 8 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  store.i32 [v1+4], 5 align 4",
		"  v2 = slotaddr s0",
		"  v3 = load.i32 [v2+4] align 4",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const slot_folded_expected[] = {
		"0: BRA b1",
		"1: MOVE $5, [s0+4].4",
		"1: MOVE [s0+4].4, v2.4",
		"1: MOVE v2.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("symbols", symbols_ir, "f", 0, 0, symbols_expected);
	expect_function_with("address used twice", address_used_twice_ir, "f", 0, 0, address_used_twice_expected);
	expect_function_with("address used by two accesses", address_folded_ir, "f", 0, 0, address_folded_expected);
	expect_function_with("slot address folded", slot_folded_ir, "f", 0, 0, slot_folded_expected);
}

/*
 * Checks the local-exec access sequence of a thread-local symbol: a call that reads the thread pointer (in a0), the
 * pointer moved to a new address register, and the symbol's offset from the thread pointer added to it (the immediate
 * the linker fills with R_68K_TLS_LE32).  A load or a store of the symbol uses the register as its base; the address of
 * the symbol is that register moved to the result.  The offset of the access is part of the immediate, not a
 * displacement, when the access names the symbol; a displacement from a pointer stays a displacement.
 */
static void
test_tls_local_exec(void)
{
	static const char *const load_ir[] = {
		"object $t size 4 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = load.i32 [$t+0] align 4",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const load_expected[] = {
		"0: BRA b1",
		"1: JSR [read_tp+0].4, {stack=0}, {hidden=0}",
		"1: MOVEA %a0.4, v1.4",
		"1: ADD $t+0 tls_le, v1.4",
		"1: MOVE [v1+0].4, v0.4",
		"1: MOVE v0.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const offset_ir[] = {
		"object $t size 16 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = load.i32 [$t+8+4] align 4",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const offset_expected[] = {
		"0: BRA b1",
		"1: JSR [read_tp+0].4, {stack=0}, {hidden=0}",
		"1: MOVEA %a0.4, v1.4",
		"1: ADD $t+8 tls_le, v1.4",
		"1: MOVE [v1+4].4, v0.4",
		"1: MOVE v0.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const address_ir[] = {
		"object $t size 16 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t+8",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const address_expected[] = {
		"0: BRA b1",
		"1: JSR [read_tp+0].4, {stack=0}, {hidden=0}",
		"1: MOVEA %a0.4, v2.4",
		"1: ADD $t+8 tls_le, v2.4",
		"1: MOVE v2.4, v0.4",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE [v3+4].4, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("thread-local load", load_ir, "f", 0, 0, load_expected);
	expect_function_with("thread-local load at an offset", offset_ir, "f", 0, 0, offset_expected);
	expect_function_with("thread-local address", address_ir, "f", 0, 0, address_expected);
}

/* Checks lower calls: arguments in the outgoing area, a direct call and an indirect one, and the result from d0. */
static void
test_lower_calls(void)
{
	static const char *const direct_and_indirect_ir[] = {
		"declare func $g",
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = call.i32 $g(i32 v1)",
		"  v3 = call.i32 v1(i32 v2, i32 5)",
		"  call.void $g()",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const direct_and_indirect_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVE v0.4, [%a7+0].4",
		"1: JSR $g+0 call, {stack=4}, {hidden=0}",
		"1: MOVE %d0.4, v1.4",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE v1.4, [%a7+0].4",
		"1: MOVE $5, [%a7+4].4",
		"1: JSR [v3+0].4, {stack=8}, {hidden=0}",
		"1: MOVE %d0.4, v2.4",
		"1: JSR $g+0 call, {stack=0}, {hidden=0}",
		"1: MOVE v2.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const narrow_arguments_without_extension_ir[] = {
		"declare func $g",
		"func $f global (i8 v1, i16 v2) -> i8 {",
		"b0:",
		"  v3 = call.i8 $g(i8 v1, i16 v2, i8 3)",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const narrow_arguments_without_extension_expected[] = {
		"0: MOVE [%a6+11].1, v0.1",
		"0: MOVE [%a6+14].2, v1.2",
		"0: BRA b1",
		"1: MOVE v0.4, [%a7+0].4",
		"1: MOVE v1.4, [%a7+4].4",
		"1: MOVE $3, [%a7+8].4",
		"1: JSR $g+0 call, {stack=12}, {hidden=0}",
		"1: MOVE %d0.4, v2.4",
		"1: MOVE v2.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const variadic_ir[] = {
		"declare func $g",
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = call.i32 $g(i32 v1, i32 7) fixed 1 variadic",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const variadic_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVE v0.4, [%a7+0].4",
		"1: MOVE $7, [%a7+4].4",
		"1: JSR $g+0 call, {stack=8}, {hidden=0}",
		"1: MOVE %d0.4, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const unused_result_ir[] = {
		"declare func $g",
		"func $f global () -> void {",
		"b0:",
		"  v1 = call.i32 $g(i32 1, i32 2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const unused_result_expected[] = {
		"0: BRA b1",
		"1: MOVE $1, [%a7+0].4",
		"1: MOVE $2, [%a7+4].4",
		"1: JSR $g+0 call, {stack=8}, {hidden=0}",
		"1: MOVE %d0.4, v0.4",
		"1: RTS mask=0",
		NULL
	};

	expect_function_with("direct and indirect", direct_and_indirect_ir, "f", 0, 0, direct_and_indirect_expected);
	expect_function_with("narrow arguments without extension", narrow_arguments_without_extension_ir, "f", 0, 0, narrow_arguments_without_extension_expected);
	expect_function_with("variadic", variadic_ir, "f", 0, 0, variadic_expected);
	expect_function_with("unused result", unused_result_ir, "f", 0, 0, unused_result_expected);
}

/* Checks lower narrow extensions: a narrow argument or result is widened to a word by the signedness of its C type. */
static void
test_lower_narrow_extensions(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global (i8 v1, i16 v2, i8 v3) -> i8 {",
		"b0:",
		"  v4 = call.i8 $g(i8 v1, i16 v2, i8 v3, i8 200)",
		"  ret v4",
		"}",
		"func $h global (i16 v1) -> i16 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const enum ir_ext extensions[4] = { IR_EXT_ZERO, IR_EXT_SIGN, IR_EXT_SIGN, IR_EXT_ZERO };
	static const char *const call_expected[] = {
		"0: MOVE [%a6+11].1, v0.1",
		"0: MOVE [%a6+14].2, v1.2",
		"0: MOVE [%a6+19].1, v2.1",
		"0: BRA b1",
		"1: MOVE v0.4, v4.4",
		"1: AND $255, v4.4",
		"1: MOVE v4.4, [%a7+0].4",
		"1: MOVE v1.4, v5.4",
		"1: EXT v5.4",
		"1: MOVE v5.4, [%a7+4].4",
		"1: MOVE v2.4, v6.4",
		"1: EXTB v6.4",
		"1: MOVE v6.4, [%a7+8].4",
		"1: MOVE $200, v7.4",
		"1: MOVE v7.4, [%a7+12].4",
		"1: JSR $g+0 call, {stack=16}, {hidden=0}",
		"1: MOVE %d0.4, v3.4",
		"1: MOVE v3.4, v8.4",
		"1: EXTB v8.4",
		"1: MOVE v8.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const half_expected[] = {
		"0: MOVE [%a6+10].2, v0.2",
		"0: BRA b1",
		"1: MOVE v0.4, v1.4",
		"1: AND $65535, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	/* The caller widens each argument by the signedness the front end recorded, and the callee widens its result. */
	fixture_parse(&fx, ir, 0);
	if (fx.parsed) {
		set_extensions(&fx, "f", extensions, 4, IR_EXT_SIGN);
		fixture_lower(&fx, "f");
	}

	if (fx.lowered) {
		zc_buf_init(&actual);
		zc_buf_init(&expected);
		print_function(&actual, &fx.module, &fx.func);
		join_lines(&expected, call_expected);
		zc_buf_putc(&expected, 0);
		compare_text("narrow call", (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);
	}

	fixture_close(&fx);

	/* A half returned as unsigned is cleared above its 16 bits. */
	fixture_parse(&fx, ir, 0);
	if (fx.parsed) {
		set_extensions(&fx, "h", extensions, 0, IR_EXT_ZERO);
		fixture_lower(&fx, "h");
	}

	if (fx.lowered) {
		zc_buf_init(&actual);
		zc_buf_init(&expected);
		print_function(&actual, &fx.module, &fx.func);
		join_lines(&expected, half_expected);
		zc_buf_putc(&expected, 0);
		compare_text("narrow return", (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);
	}

	fixture_close(&fx);
}

/* Checks lower integer pair arithmetic: a 64-bit add, subtract and negate: the extended chain over the two halves, and the logic on each half. */
static void
test_lower_integer_pair_arithmetic(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = add.i64 v1, v2",
		"  v4 = sub.i64 v3, 5",
		"  v5 = neg.i64 v4",
		"  v6 = and.i64 v5, v1",
		"  v7 = xor.i64 v6, v2",
		"  v8 = not.i64 v7",
		"  ret v8",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: MOVE [%a6+20].4, v2.4",
		"0: MOVE [%a6+16].4, v3.4",
		"0: BRA b1",
		"1: MOVE v0.4, v4.4",
		"1: ADD v2.4, v4.4",
		"1: MOVE v1.4, v5.4",
		"1: ADDX v3.4, v5.4",
		"1: MOVEQ $0, v16.4",
		"1: MOVE v4.4, v6.4",
		"1: SUB $5, v6.4",
		"1: MOVE v5.4, v7.4",
		"1: SUBX v16.4, v7.4",
		"1: MOVE v6.4, v8.4",
		"1: MOVE v7.4, v9.4",
		"1: NEG v8.4",
		"1: NEGX v9.4",
		"1: MOVE v8.4, v10.4",
		"1: AND v0.4, v10.4",
		"1: MOVE v9.4, v11.4",
		"1: AND v1.4, v11.4",
		"1: MOVE v10.4, v12.4",
		"1: EOR v2.4, v12.4",
		"1: MOVE v11.4, v13.4",
		"1: EOR v3.4, v13.4",
		"1: MOVE v12.4, v14.4",
		"1: NOT v14.4",
		"1: MOVE v13.4, v15.4",
		"1: NOT v15.4",
		"1: MOVE v15.4, %d0.4",
		"1: MOVE v14.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const in_place_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v1 = add.i64 v1, v2",
		"  v2 = sub.i64 v1, v2",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const in_place_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: MOVE [%a6+20].4, v2.4",
		"0: MOVE [%a6+16].4, v3.4",
		"0: BRA b1",
		"1: ADD v2.4, v0.4",
		"1: ADDX v3.4, v1.4",
		"1: MOVE v0.4, v4.4",
		"1: SUB v2.4, v4.4",
		"1: MOVE v4.4, v2.4",
		"1: MOVE v1.4, v5.4",
		"1: SUBX v3.4, v5.4",
		"1: MOVE v5.4, v3.4",
		"1: MOVE v3.4, %d0.4",
		"1: MOVE v2.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};

	expect_function_with("pair arithmetic", ir, "f", 0, 0, expected);
	expect_function_with("pair in place", in_place_ir, "f", 0, 0, in_place_expected);
}

/* Checks lower integer pair shift: a shift by a constant moves the bits that cross the halves, and a count of 32 or more moves a whole half. */
static void
test_lower_integer_pair_shift(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = shl.i64 v1, 3",
		"  v3 = lshr.i64 v2, 20",
		"  v4 = ashr.i64 v3, 40",
		"  v5 = shl.i64 v4, 32",
		"  v6 = lshr.i64 v5, 0",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: MOVE v0.4, v12.4",
		"1: MOVEQ $29, v13.4",
		"1: LSR v13.4, v12.4",
		"1: MOVE v1.4, v3.4",
		"1: LSL $3, v3.4",
		"1: OR v12.4, v3.4",
		"1: MOVE v0.4, v2.4",
		"1: LSL $3, v2.4",
		"1: MOVE v3.4, v14.4",
		"1: MOVEQ $12, v15.4",
		"1: LSL v15.4, v14.4",
		"1: MOVE v2.4, v4.4",
		"1: MOVEQ $20, v16.4",
		"1: LSR v16.4, v4.4",
		"1: OR v14.4, v4.4",
		"1: MOVE v3.4, v5.4",
		"1: MOVEQ $20, v17.4",
		"1: LSR v17.4, v5.4",
		"1: MOVE v5.4, v6.4",
		"1: ASR $8, v6.4",
		"1: MOVE v5.4, v7.4",
		"1: MOVEQ $31, v18.4",
		"1: ASR v18.4, v7.4",
		"1: MOVE v6.4, v9.4",
		"1: MOVEQ $0, v8.4",
		"1: MOVE v8.4, v10.4",
		"1: MOVE v9.4, v11.4",
		"1: MOVE v11.4, %d0.4",
		"1: MOVE v10.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const right_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = lshr.i64 v1, 33",
		"  v3 = ashr.i64 v2, 32",
		"  v4 = shl.i64 v3, 63",
		"  v5 = lshr.i64 v4, 8",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const right_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: MOVE v1.4, v2.4",
		"1: LSR $1, v2.4",
		"1: MOVEQ $0, v3.4",
		"1: MOVE v3.4, v4.4",
		"1: MOVE v3.4, v5.4",
		"1: MOVEQ $31, v10.4",
		"1: ASR v10.4, v5.4",
		"1: MOVE v4.4, v7.4",
		"1: MOVEQ $31, v11.4",
		"1: LSL v11.4, v7.4",
		"1: MOVEQ $0, v6.4",
		"1: MOVE v7.4, v12.4",
		"1: MOVEQ $24, v13.4",
		"1: LSL v13.4, v12.4",
		"1: MOVE v6.4, v8.4",
		"1: LSR $8, v8.4",
		"1: OR v12.4, v8.4",
		"1: MOVE v7.4, v9.4",
		"1: LSR $8, v9.4",
		"1: MOVE v9.4, %d0.4",
		"1: MOVE v8.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};

	expect_function_with("pair shift", ir, "f", 0, 0, expected);
	expect_function_with("pair shift right and 63", right_ir, "f", 0, 0, right_expected);
}

/* Checks lower integer pair compare: equality is the or of the exclusive ors of the halves; an order is the borrow of a subtraction with borrow, with "greater" made by exchanging the operands. */
static void
test_lower_integer_pair_compare(void)
{
	static const char *const equal_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.eq.i64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const equal_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: MOVE [%a6+20].4, v2.4",
		"0: MOVE [%a6+16].4, v3.4",
		"0: BRA b1",
		"1: MOVE v0.4, v5.4",
		"1: EOR v2.4, v5.4",
		"1: MOVE v1.4, v6.4",
		"1: EOR v3.4, v6.4",
		"1: OR v6.4, v5.4",
		"1: SCC EQ, v4.1",
		"1: AND $1, v4.4",
		"1: MOVE v4.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const less_constant_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.slt.i64 v1, 7",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const less_constant_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: MOVEQ $0, v3.4",
		"1: MOVE v0.4, v4.4",
		"1: SUB $7, v4.4",
		"1: MOVE v1.4, v5.4",
		"1: SUBX v3.4, v5.4",
		"1: SCC LT, v2.1",
		"1: AND $1, v2.4",
		"1: MOVE v2.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const greater_branch_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.ugt.i64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const greater_branch_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: MOVE [%a6+20].4, v2.4",
		"0: MOVE [%a6+16].4, v3.4",
		"0: BRA b1",
		"1: MOVE v2.4, v5.4",
		"1: SUB v0.4, v5.4",
		"1: MOVE v3.4, v6.4",
		"1: SUBX v1.4, v6.4",
		"1: BCC CS, b2",
		"1: BRA b3",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $0, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const constant_first_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.ne.i64 9, v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const constant_first_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: MOVE v0.4, v3.4",
		"1: EOR $9, v3.4",
		"1: MOVE v1.4, v4.4",
		"1: EOR $0, v4.4",
		"1: OR v4.4, v3.4",
		"1: SCC NE, v2.1",
		"1: AND $1, v2.4",
		"1: MOVE v2.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("pair equal", equal_ir, "f", 0, 0, equal_expected);
	expect_function_with("pair less than a constant", less_constant_ir, "f", 0, 0, less_constant_expected);
	expect_function_with("pair greater in a branch", greater_branch_ir, "f", 0, 0, greater_branch_expected);
	expect_function_with("pair constant first", constant_first_ir, "f", 0, 0, constant_first_expected);
}

/* Checks lower integer pair convert: the extensions to and the truncations from 64 bits, the sign by an arithmetic shift of 31. */
static void
test_lower_integer_pair_convert(void)
{
	static const char *const sext32_ir[] = {
		"func $f global (i32 v1) -> i64 {",
		"b0:",
		"  v2 = sext.i64.i32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const sext32_expected[] = {
		"0: MOVE [%a6+8].4, v2.4",
		"0: BRA b1",
		"1: MOVE v2.4, v0.4",
		"1: MOVE v2.4, v1.4",
		"1: MOVEQ $31, v3.4",
		"1: ASR v3.4, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: MOVE v0.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const zext8_ir[] = {
		"func $f global (i8 v1) -> i64 {",
		"b0:",
		"  v2 = zext.i64.i8 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const zext8_expected[] = {
		"0: MOVE [%a6+11].1, v2.1",
		"0: BRA b1",
		"1: MOVE v2.4, v3.4",
		"1: AND $255, v3.4",
		"1: MOVE v3.4, v0.4",
		"1: MOVEQ $0, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: MOVE v0.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const sext16_ir[] = {
		"func $f global (i16 v1) -> i64 {",
		"b0:",
		"  v2 = sext.i64.i16 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const sext16_expected[] = {
		"0: MOVE [%a6+10].2, v2.2",
		"0: BRA b1",
		"1: MOVE v2.4, v3.4",
		"1: EXT v3.4",
		"1: MOVE v3.4, v0.4",
		"1: MOVE v3.4, v1.4",
		"1: MOVEQ $31, v4.4",
		"1: ASR v4.4, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: MOVE v0.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const truncate_ir[] = {
		"func $f global (i64 v1) -> i16 {",
		"b0:",
		"  v2 = trunc.i16.i64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const truncate_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: MOVE v0.4, v2.4",
		"1: MOVE v2.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const constants_ir[] = {
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = sext.i64.i32 0x80000000",
		"  v2 = zext.i64.i32 0x80000000",
		"  v3 = add.i64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const constants_expected[] = {
		"0: BRA b1",
		"1: MOVE $-2147483648, v0.4",
		"1: MOVEQ $-1, v1.4",
		"1: MOVE $-2147483648, v2.4",
		"1: MOVEQ $0, v3.4",
		"1: MOVE v0.4, v4.4",
		"1: ADD v2.4, v4.4",
		"1: MOVE v1.4, v5.4",
		"1: ADDX v3.4, v5.4",
		"1: MOVE v5.4, %d0.4",
		"1: MOVE v4.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};

	expect_function_with("sext 32", sext32_ir, "f", 0, 0, sext32_expected);
	expect_function_with("zext 8", zext8_ir, "f", 0, 0, zext8_expected);
	expect_function_with("sext 16", sext16_ir, "f", 0, 0, sext16_expected);
	expect_function_with("truncate", truncate_ir, "f", 0, 0, truncate_expected);
	expect_function_with("constants", constants_ir, "f", 0, 0, constants_expected);
}

/* Checks lower integer pair memory: the high half of a 64-bit value is at the lower address, and so is the high half of a double. */
static void
test_lower_integer_pair_memory(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1) -> i64 {",
		"b0:",
		"  v2 = load.i64 [v1+8] align 2",
		"  store.i64 [v1+16], v2 align 2",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+8].4, v2.4",
		"0: BRA b1",
		"1: MOVEA v2.4, v3.4",
		"1: MOVE [v3+12].4, v0.4",
		"1: MOVE [v3+8].4, v1.4",
		"1: MOVEA v2.4, v4.4",
		"1: MOVE v0.4, [v4+20].4",
		"1: MOVE v1.4, [v4+16].4",
		"1: MOVE v1.4, %d0.4",
		"1: MOVE v0.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};

	expect_function_with("pair memory", ir, "f", 0, 0, expected);
}

/* Checks lower integer pair call: a 64-bit argument is two words with the high word first, and the result comes back with the high word in d0. */
static void
test_lower_integer_pair_call(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = call.i64 $g(i64 v1, i32 3)",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: MOVE v0.4, [%a7+4].4",
		"1: MOVE v1.4, [%a7+0].4",
		"1: MOVE $3, [%a7+8].4",
		"1: JSR $g+0 call, {stack=12}, {hidden=0}",
		"1: MOVE %d0.4, v3.4",
		"1: MOVE %d1.4, v2.4",
		"1: MOVE v3.4, %d0.4",
		"1: MOVE v2.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};

	expect_function_with("pair call", ir, "f", 0, 0, expected);
}

/* Checks lower switch table: a dense switch is a jump table indexed by the value; the table block loads the table's address and the entry and jumps to their sum. */
static void
test_lower_switch_table(void)
{
	static const char *const table_ir[] = {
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
	static const char *const table_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVE v0.4, v1.4",
		"1: SUB $1, v1.4",
		"1: CMP $4, v1.4",
		"1: BCC HI, b5",
		"1: BRA b6",
		"2: MOVEQ $10, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $20, %d0.4",
		"3: RTS mask=1",
		"4: MOVEQ $30, %d0.4",
		"4: RTS mask=1",
		"5: MOVEQ $0, %d0.4",
		"5: RTS mask=1",
		"6: LEA $0, v2.4",
		"6: MOVE [v2+v1*4+0].4, v3.4",
		"6: JMP_TABLE [v2+v3*1+0].4, $0",
		"6: JT_TARGET b2",
		"6: JT_TARGET b3",
		"6: JT_TARGET b4",
		"6: JT_TARGET b5",
		"6: JT_TARGET b2",
		NULL
	};
	static const char *const zero_based_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [0: b1, 1: b2, 2: b1, 3: b2] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		NULL
	};
	static const char *const zero_based_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVE v0.4, v1.4",
		"1: CMP $3, v1.4",
		"1: BCC HI, b4",
		"1: BRA b5",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		"4: MOVEQ $3, %d0.4",
		"4: RTS mask=1",
		"5: LEA $0, v2.4",
		"5: MOVE [v2+v1*4+0].4, v3.4",
		"5: JMP_TABLE [v2+v3*1+0].4, $0",
		"5: JT_TARGET b2",
		"5: JT_TARGET b3",
		"5: JT_TARGET b2",
		"5: JT_TARGET b3",
		NULL
	};

	expect_function_with("table", table_ir, "f", 0, 0, table_expected);
	expect_function_with("table from zero", zero_based_ir, "f", 0, 0, zero_based_expected);
}

/* Checks lower switch chain: a sparse or narrow switch is a chain of compares; a constant selector goes straight to its block; a 64-bit switch compares the halves. */
static void
test_lower_switch_chain(void)
{
	static const char *const narrow_chain_ir[] = {
		"func $f global (i8 v1) -> i32 {",
		"b0:",
		"  switch.i8 v1 [1: b1, 100: b2] default b3",
		"b1:",
		"  ret 10",
		"b2:",
		"  ret 20",
		"b3:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const narrow_chain_expected[] = {
		"0: MOVE [%a6+11].1, v0.1",
		"0: BRA b1",
		"1: MOVE v0.4, v1.4",
		"1: AND $255, v1.4",
		"1: CMP $1, v1.4",
		"1: BCC EQ, b2",
		"1: BRA b5",
		"2: MOVEQ $10, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $20, %d0.4",
		"3: RTS mask=1",
		"4: MOVEQ $0, %d0.4",
		"4: RTS mask=1",
		"5: CMP $100, v1.4",
		"5: BCC EQ, b3",
		"5: BRA b4",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  switch.i32 5 [1: b1, 5: b2] default b3",
		"b1:",
		"  ret 10",
		"b2:",
		"  ret 20",
		"b3:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: BRA b1",
		"1: BRA b3",
		"2: MOVEQ $10, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $20, %d0.4",
		"3: RTS mask=1",
		"4: MOVEQ $0, %d0.4",
		"4: RTS mask=1",
		NULL
	};
	static const char *const wide_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  switch.i64 v1 [1: b1, 0x100000002: b2] default b3",
		"b1:",
		"  ret 10",
		"b2:",
		"  ret 20",
		"b3:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const wide_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: CMP $1, v0.4",
		"1: BCC NE, b5",
		"1: BRA b6",
		"2: MOVEQ $10, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $20, %d0.4",
		"3: RTS mask=1",
		"4: MOVEQ $0, %d0.4",
		"4: RTS mask=1",
		"5: CMP $2, v0.4",
		"5: BCC NE, b4",
		"5: BRA b7",
		"6: CMP $0, v1.4",
		"6: BCC EQ, b2",
		"6: BRA b5",
		"7: CMP $1, v1.4",
		"7: BCC EQ, b3",
		"7: BRA b4",
		NULL
	};

	expect_function_with("narrow chain", narrow_chain_ir, "f", 0, 0, narrow_chain_expected);
	expect_function_with("constant selector", constant_ir, "f", 0, 0, constant_expected);
	expect_function_with("wide chain", wide_ir, "f", 0, 0, wide_expected);
}

/* Checks lower struct arguments: an aggregate argument is copied inline into the argument area and an aggregate parameter into its slot. */
static void
test_lower_struct_arguments(void)
{
	static const char *const call_with_aggregates_ir[] = {
		"agg A0 size 12 align 4",
		"agg A1 size 40 align 4",
		"agg A2 size 3 align 1",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 12 align 4 taken",
		"  slot s1 size 40 align 4 taken",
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
	static const char *const call_with_aggregates_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v3.4",
		"1: MOVE v3.4, v0.4",
		"1: LEA [s1+0].4, v4.4",
		"1: MOVE v4.4, v1.4",
		"1: LEA [s2+0].4, v5.4",
		"1: MOVE v5.4, v2.4",
		"1: MOVEA v0.4, v6.4",
		"1: MOVE [v6+0].4, [%a7+0].4",
		"1: MOVE [v6+4].4, [%a7+4].4",
		"1: MOVE [v6+8].4, [%a7+8].4",
		"1: MOVEA v1.4, v7.4",
		"1: MOVE [v7+0].4, [%a7+12].4",
		"1: MOVE [v7+4].4, [%a7+16].4",
		"1: MOVE [v7+8].4, [%a7+20].4",
		"1: MOVE [v7+12].4, [%a7+24].4",
		"1: MOVE [v7+16].4, [%a7+28].4",
		"1: MOVE [v7+20].4, [%a7+32].4",
		"1: MOVE [v7+24].4, [%a7+36].4",
		"1: MOVE [v7+28].4, [%a7+40].4",
		"1: MOVE [v7+32].4, [%a7+44].4",
		"1: MOVE [v7+36].4, [%a7+48].4",
		"1: MOVEA v2.4, v8.4",
		"1: MOVE [v8+0].1, [%a7+53].1",
		"1: MOVE [v8+1].1, [%a7+54].1",
		"1: MOVE [v8+2].1, [%a7+55].1",
		"1: MOVE $7, [%a7+56].4",
		"1: JSR $g+0 call, {stack=60}, {hidden=0}",
		"1: RTS mask=0",
		NULL
	};
	static const char *const aggregate_parameter_ir[] = {
		"agg A0 size 12 align 4",
		"agg A1 size 3 align 1",
		"func $f global (blk A0 s0, blk A1 s1, i32 v1) -> void {",
		"  slot s0 size 12 align 4 taken",
		"  slot s1 size 3 align 1 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const aggregate_parameter_expected[] = {
		"0: MOVE [%a6+8].4, [s0+0].4",
		"0: MOVE [%a6+12].4, [s0+4].4",
		"0: MOVE [%a6+16].4, [s0+8].4",
		"0: MOVE [%a6+21].1, [s1+0].1",
		"0: MOVE [%a6+22].1, [s1+1].1",
		"0: MOVE [%a6+23].1, [s1+2].1",
		"0: MOVE [%a6+24].4, v0.4",
		"0: BRA b1",
		"1: RTS mask=0",
		NULL
	};

	expect_function_with("call with aggregates", call_with_aggregates_ir, "f", 0, 0, call_with_aggregates_expected);
	expect_function_with("aggregate parameter", aggregate_parameter_ir, "f", 0, 0, aggregate_parameter_expected);
}

/* Checks lower struct result: an aggregate of an integer's size comes back in d0 and d1; any other through a pointer the caller passes in a0. */
static void
test_lower_struct_result(void)
{
	static const char *const callee_ir[] = {
		"agg A0 size 12 align 4",
		"func $f global (i32 v1) -> blk A0 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const callee_expected[] = {
		"0: MOVEA %a0.4, v2.4",
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: LEA [s0+0].4, v3.4",
		"1: MOVE v3.4, v1.4",
		"1: MOVEA v1.4, v4.4",
		"1: MOVE [v4+0].4, [v2+0].4",
		"1: MOVE [v4+4].4, [v2+4].4",
		"1: MOVE [v4+8].4, [v2+8].4",
		"1: MOVE v2.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const caller_ir[] = {
		"agg A0 size 12 align 4",
		"declare func $g",
		"func $f global () -> i32 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.blk $g() ret A0 [v1]",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const caller_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v1.4",
		"1: MOVE v1.4, v0.4",
		"1: MOVEA v0.4, v2.4",
		"1: LEA [v2+0].4, %a0.4",
		"1: JSR $g+0 call, {stack=0}, {hidden=1}",
		"1: MOVEQ $0, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const registers_callee_ir[] = {
		"agg A0 size 8 align 2",
		"func $f global (i32 v1) -> blk A0 {",
		"  slot s0 size 8 align 2 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const registers_callee_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: LEA [s0+0].4, v2.4",
		"1: MOVE v2.4, v1.4",
		"1: MOVEA v1.4, v3.4",
		"1: MOVE [v3+0].4, %d0.4",
		"1: MOVE [v3+4].4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const registers_caller_ir[] = {
		"agg A0 size 8 align 2",
		"agg A1 size 2 align 2",
		"declare func $g",
		"declare func $h",
		"func $f global () -> i32 {",
		"  slot s0 size 8 align 2 taken",
		"  slot s1 size 2 align 2 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  call.blk $g() ret A0 [v1]",
		"  call.blk $h() ret A1 [v2]",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const registers_caller_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v2.4",
		"1: MOVE v2.4, v0.4",
		"1: LEA [s1+0].4, v3.4",
		"1: MOVE v3.4, v1.4",
		"1: JSR $g+0 call, {stack=0}, {hidden=0}",
		"1: MOVEA v0.4, v4.4",
		"1: MOVE %d0.4, [v4+0].4",
		"1: MOVE %d1.4, [v4+4].4",
		"1: JSR $h+0 call, {stack=0}, {hidden=0}",
		"1: MOVEA v1.4, v5.4",
		"1: MOVE %d0.2, [v5+0].2",
		"1: MOVEQ $0, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const large_aggregate_by_the_library_ir[] = {
		"agg A0 size 40 align 4",
		"func $f global (blk A0 s0) -> blk A0 {",
		"  slot s0 size 40 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const large_aggregate_by_the_library_expected[] = {
		"0: MOVEA %a0.4, v1.4",
		"0: LEA [s0+0].4, v2.4",
		"0: LEA [%a6+8].4, v3.4",
		"0: MOVE v2.4, [%a7+0].4",
		"0: MOVE v3.4, [%a7+4].4",
		"0: MOVE $40, [%a7+8].4",
		"0: JSR $memcpy+0 call, {stack=12}, {hidden=0}",
		"0: BRA b1",
		"1: LEA [s0+0].4, v4.4",
		"1: MOVE v4.4, v0.4",
		"1: MOVEA v0.4, v5.4",
		"1: MOVE v1.4, [%a7+0].4",
		"1: MOVE v5.4, [%a7+4].4",
		"1: MOVE $40, [%a7+8].4",
		"1: JSR $memcpy+0 call, {stack=12}, {hidden=0}",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("callee", callee_ir, "f", 0, 0, callee_expected);
	expect_function_with("caller", caller_ir, "f", 0, 0, caller_expected);
	expect_function_with("callee in registers", registers_callee_ir, "f", 0, 0, registers_callee_expected);
	expect_function_with("caller in registers", registers_caller_ir, "f", 0, 0, registers_caller_expected);
	expect_function_with("large aggregate by the library", large_aggregate_by_the_library_ir, "f", 0, 0, large_aggregate_by_the_library_expected);
}

/* Lowers a function and compares its machine code with an expected text built by the caller. */
static void
expect_function_text(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	int soft,
	const struct zc_buf *expected_text)
{
	struct fixture fx;
	struct zc_buf actual;

	/* Reads the module and lowers the function. */
	fixture_parse(&fx, ir_lines, soft);
	if (fx.parsed)
		fixture_lower(&fx, function);

	/* Compares the printed machine code with the text. */
	if (fx.lowered) {
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.func);
		compare_text(name, (const char *)actual.data, (const char *)expected_text->data);
		zc_buf_free(&actual);
	}

	fixture_close(&fx);
}

/* Appends the lines of count pieces of a copy: each moves size bytes from the source base to the destination base, from offset first on. */
static void
append_copy_pieces(
	struct zc_buf *out,
	unsigned source_base,
	unsigned destination_base,
	unsigned first,
	unsigned count,
	unsigned size)
{
	unsigned number;

	/* One line for each piece. */
	for (number = 0;
	     number < count;
	     number++)
		zc_buf_printf(out, "1: MOVE [v%u+%u].%u, [v%u+%u].%u\n", source_base, first + number * size, size, destination_base, first + number * size, size);
}

/* Checks lower block memory: a block copy and fill: inline when small, by the library when large; the pieces are as wide as the alignment allows. */
static void
test_lower_block_memory(void)
{
	static const char *const memcpy_and_memset_ir[] = {
		"func $f global (i32 v1, i32 v2, i32 v3) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 13 align 1",
		"  memcpy [v1], [v2] size 200 align 8",
		"  memset [v1], 1 size 5 align 1",
		"  memset [v1], v3 size 7 align 1",
		"  memset [v1], 0 size 256 align 8",
		"  memset [v1], v3 size 100 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const piece_boundaries_ir[] = {
		"func $f global (i32 v1, i32 v2, i32 v3) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 14 align 2",
		"  memcpy [v1], [v2] size 15 align 2",
		"  memcpy [v1], [v2] size 2 align 2",
		"  memcpy [v1], [v2] size 32 align 4",
		"  memcpy [v1], [v2] size 33 align 4",
		"  memset [v1], 255 size 4 align 4",
		"  memset [v1], 128 size 3 align 2",
		"  memset [v1], 7 size 2 align 2",
		"  memset [v1], v3 size 6 align 4",
		"  ret",
		"}",
		NULL
	};
	struct zc_buf expected;
	unsigned number;

	/* The first function: bytes for an unaligned copy, a call for a large one, bytes of a constant, a repeated byte, calls for large fills. */
	zc_buf_init(&expected);
	zc_buf_puts(&expected, "0: MOVE [%a6+8].4, v0.4\n0: MOVE [%a6+12].4, v1.4\n0: MOVE [%a6+16].4, v2.4\n0: BRA b1\n");
	zc_buf_puts(&expected, "1: MOVEA v0.4, v3.4\n1: MOVEA v1.4, v4.4\n");
	append_copy_pieces(&expected, 4, 3, 0, 13, 1);
	zc_buf_puts(&expected, "1: MOVEA v0.4, v5.4\n1: MOVEA v1.4, v6.4\n");
	zc_buf_puts(&expected, "1: MOVE v5.4, [%a7+0].4\n1: MOVE v6.4, [%a7+4].4\n1: MOVE $200, [%a7+8].4\n1: JSR $memcpy+0 call, {stack=12}, {hidden=0}\n");
	zc_buf_puts(&expected, "1: MOVEA v0.4, v7.4\n");
	for (number = 0;
	     number < 5;
	     number++)
		zc_buf_printf(&expected, "1: MOVE $1, [v7+%u].1\n", number);

	zc_buf_puts(&expected, "1: MOVEA v0.4, v8.4\n1: MOVE v2.4, v9.4\n1: AND $255, v9.4\n1: MULS $16843009, v9.4\n");
	for (number = 0;
	     number < 7;
	     number++)
		zc_buf_printf(&expected, "1: MOVE v9.1, [v8+%u].1\n", number);

	zc_buf_puts(&expected, "1: MOVEA v0.4, v10.4\n1: MOVE v10.4, [%a7+0].4\n1: MOVE $0, [%a7+4].4\n1: MOVE $256, [%a7+8].4\n1: JSR $memset+0 call, {stack=12}, {hidden=0}\n");
	zc_buf_puts(&expected, "1: MOVEA v0.4, v11.4\n1: MOVE v11.4, [%a7+0].4\n1: MOVE v2.4, [%a7+4].4\n1: MOVE $100, [%a7+8].4\n1: JSR $memset+0 call, {stack=12}, {hidden=0}\n");
	zc_buf_puts(&expected, "1: RTS mask=0\n");
	zc_buf_putc(&expected, 0);
	expect_function_text("memcpy and memset", memcpy_and_memset_ir, "f", 0, &expected);
	zc_buf_free(&expected);

	/* The second function: the edges of the pieces with an alignment of 2 and of 4. */
	zc_buf_init(&expected);
	zc_buf_puts(&expected, "0: MOVE [%a6+8].4, v0.4\n0: MOVE [%a6+12].4, v1.4\n0: MOVE [%a6+16].4, v2.4\n0: BRA b1\n");
	zc_buf_puts(&expected, "1: MOVEA v0.4, v3.4\n1: MOVEA v1.4, v4.4\n");
	append_copy_pieces(&expected, 4, 3, 0, 3, 4);
	append_copy_pieces(&expected, 4, 3, 12, 1, 2);
	zc_buf_puts(&expected, "1: MOVEA v0.4, v5.4\n1: MOVEA v1.4, v6.4\n");
	append_copy_pieces(&expected, 6, 5, 0, 3, 4);
	append_copy_pieces(&expected, 6, 5, 12, 1, 2);
	append_copy_pieces(&expected, 6, 5, 14, 1, 1);
	zc_buf_puts(&expected, "1: MOVEA v0.4, v7.4\n1: MOVEA v1.4, v8.4\n");
	append_copy_pieces(&expected, 8, 7, 0, 1, 2);
	zc_buf_puts(&expected, "1: MOVEA v0.4, v9.4\n1: MOVEA v1.4, v10.4\n");
	append_copy_pieces(&expected, 10, 9, 0, 8, 4);
	zc_buf_puts(&expected, "1: MOVEA v0.4, v11.4\n1: MOVEA v1.4, v12.4\n1: MOVE v11.4, [%a7+0].4\n1: MOVE v12.4, [%a7+4].4\n1: MOVE $33, [%a7+8].4\n1: JSR $memcpy+0 call, {stack=12}, {hidden=0}\n");
	zc_buf_puts(&expected, "1: MOVEA v0.4, v13.4\n1: MOVE $-1, [v13+0].4\n");
	zc_buf_puts(&expected, "1: MOVEA v0.4, v14.4\n1: MOVE $-32640, [v14+0].2\n1: MOVE $-128, [v14+2].1\n");
	zc_buf_puts(&expected, "1: MOVEA v0.4, v15.4\n1: MOVE $1799, [v15+0].2\n");
	zc_buf_puts(&expected, "1: MOVEA v0.4, v16.4\n1: MOVE v2.4, v17.4\n1: AND $255, v17.4\n1: MULS $16843009, v17.4\n1: MOVE v17.4, [v16+0].4\n1: MOVE v17.2, [v16+4].2\n");
	zc_buf_puts(&expected, "1: RTS mask=0\n");
	zc_buf_putc(&expected, 0);
	expect_function_text("piece boundaries", piece_boundaries_ir, "f", 0, &expected);
	zc_buf_free(&expected);
}

/* Checks lower alloca and stack: the stack pointer moves down by the size rounded to 4; the position is the stack pointer. */
static void
test_lower_alloca_and_stack(void)
{
	static const char *const alloca_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = alloca v1 align 4",
		"  v3 = alloca 40 align 2",
		"  v4 = stacksave",
		"  stackrestore v4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const alloca_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVE v0.4, v4.4",
		"1: ADD $3, v4.4",
		"1: AND $-4, v4.4",
		"1: SUB v4.4, %a7.4",
		"1: ALLOCA_ADDR v1.4",
		"1: MOVEQ $40, v5.4",
		"1: ADD $3, v5.4",
		"1: AND $-4, v5.4",
		"1: SUB v5.4, %a7.4",
		"1: ALLOCA_ADDR v2.4",
		"1: MOVE %a7.4, v3.4",
		"1: MOVEA v3.4, %a7.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("alloca", alloca_ir, "f", 0, 0, alloca_expected);
}

/* Checks lower variadic: va_start, va_arg and va_copy on a list that is a pointer into the argument area. */
static void
test_lower_variadic(void)
{
	static const char *const va_ir[] = {
		"func $f global (i32 v1, ...) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"  slot s1 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = slotaddr s1",
		"  vastart [v2]",
		"  v4 = vaarg.i32 [v2]",
		"  v5 = vaarg.i64 [v2]",
		"  vacopy [v3], [v2]",
		"  vaend [v2]",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const va_expected[] = {
		"0: MOVE [%a6+8].4, v2.4",
		"0: BRA b1",
		"1: LEA [s0+0].4, v6.4",
		"1: MOVE v6.4, v3.4",
		"1: LEA [s1+0].4, v7.4",
		"1: MOVE v7.4, v4.4",
		"1: MOVEA v3.4, v8.4",
		"1: LEA [%a6+12].4, v9.4",
		"1: MOVE v9.4, [v8+0].4",
		"1: MOVEA v3.4, v10.4",
		"1: MOVEA [v10+0].4, v11.4",
		"1: MOVE [v11+0].4, v5.4",
		"1: ADD $4, v11.4",
		"1: MOVE v11.4, [v10+0].4",
		"1: MOVEA v3.4, v12.4",
		"1: MOVEA [v12+0].4, v13.4",
		"1: MOVE [v13+4].4, v0.4",
		"1: MOVE [v13+0].4, v1.4",
		"1: ADD $8, v13.4",
		"1: MOVE v13.4, [v12+0].4",
		"1: MOVEA v4.4, v14.4",
		"1: MOVEA v3.4, v15.4",
		"1: MOVE [v15+0].4, [v14+0].4",
		"1: MOVE v5.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const aggregate_argument_ir[] = {
		"agg A0 size 12 align 4",
		"func $f global (...) -> void {",
		"  slot s0 size 4 align 4 taken",
		"  slot s1 size 12 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  vastart [v1]",
		"  vaarg.blk A0 [v1], [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char *const aggregate_argument_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v2.4",
		"1: MOVE v2.4, v0.4",
		"1: LEA [s1+0].4, v3.4",
		"1: MOVE v3.4, v1.4",
		"1: MOVEA v0.4, v4.4",
		"1: LEA [%a6+8].4, v5.4",
		"1: MOVE v5.4, [v4+0].4",
		"1: MOVEA v0.4, v6.4",
		"1: MOVEA [v6+0].4, v7.4",
		"1: MOVEA v1.4, v8.4",
		"1: MOVE [v7+0].4, [v8+0].4",
		"1: MOVE [v7+4].4, [v8+4].4",
		"1: MOVE [v7+8].4, [v8+8].4",
		"1: ADD $12, v7.4",
		"1: MOVE v7.4, [v6+0].4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const narrow_argument_ir[] = {
		"agg A0 size 2 align 1",
		"func $f global (...) -> i16 {",
		"  slot s0 size 4 align 4 taken",
		"  slot s1 size 2 align 1 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  vastart [v1]",
		"  v3 = vaarg.i8 [v1]",
		"  v4 = vaarg.i16 [v1]",
		"  vaarg.blk A0 [v1], [v2]",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const narrow_argument_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v4.4",
		"1: MOVE v4.4, v0.4",
		"1: LEA [s1+0].4, v5.4",
		"1: MOVE v5.4, v1.4",
		"1: MOVEA v0.4, v6.4",
		"1: LEA [%a6+8].4, v7.4",
		"1: MOVE v7.4, [v6+0].4",
		"1: MOVEA v0.4, v8.4",
		"1: MOVEA [v8+0].4, v9.4",
		"1: MOVE [v9+3].1, v2.1",
		"1: ADD $4, v9.4",
		"1: MOVE v9.4, [v8+0].4",
		"1: MOVEA v0.4, v10.4",
		"1: MOVEA [v10+0].4, v11.4",
		"1: MOVE [v11+2].2, v3.2",
		"1: ADD $4, v11.4",
		"1: MOVE v11.4, [v10+0].4",
		"1: MOVEA v0.4, v12.4",
		"1: MOVEA [v12+0].4, v13.4",
		"1: MOVEA v1.4, v14.4",
		"1: MOVE [v13+2].1, [v14+0].1",
		"1: MOVE [v13+3].1, [v14+1].1",
		"1: ADD $4, v13.4",
		"1: MOVE v13.4, [v12+0].4",
		"1: MOVE v3.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("va", va_ir, "f", 0, 0, va_expected);
	expect_function_with("aggregate argument", aggregate_argument_ir, "f", 0, 0, aggregate_argument_expected);
	expect_function_with("narrow argument", narrow_argument_ir, "f", 0, 0, narrow_argument_expected);
}

/* Checks lower hard float moves: with the FPU a float or a double lives in a frame slot of eight bytes laid out as its memory image, and moves as words; a result comes back in fp0. */
static void
test_lower_hard_float_moves(void)
{
	static const char *const moves_ir[] = {
		"declare func $g",
		"declare func $h",
		"func $f global (f32 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = const.f32 0x3fc00000",
		"  v4 = const.f64 0x4004000000000000",
		"  v5 = copy.f64 v2",
		"  v6 = load.f32 [$g+0] align 4",
		"  store.f64 [$g+8], v5 align 4",
		"  v7 = call.f64 $h(f64 v5, f32 v1)",
		"  v8 = call.f32 $g()",
		"  call.void $h(f64 v2)",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const moves_expected[] = {
		"0: MOVE [%a6+8].4, [s0+0].4",
		"0: MOVE [%a6+16].4, [s1+4].4",
		"0: MOVE [%a6+12].4, [s1+0].4",
		"0: BRA b1",
		"1: MOVE $1069547520, [s2+0].4",
		"1: MOVE $0, [s3+4].4",
		"1: MOVE $1074003968, [s3+0].4",
		"1: MOVE [s1+4].4, [s4+4].4",
		"1: MOVE [s1+0].4, [s4+0].4",
		"1: MOVE [$g+0 pcrel].4, [s5+0].4",
		"1: MOVE [s4+4].4, [$g+12 pcrel].4",
		"1: MOVE [s4+0].4, [$g+8 pcrel].4",
		"1: MOVE [s4+4].4, [%a7+4].4",
		"1: MOVE [s4+0].4, [%a7+0].4",
		"1: MOVE [s0+0].4, [%a7+8].4",
		"1: JSR $h+0 call, {stack=12}, {hidden=0}",
		"1: FMOVE %fp0.4, [s6+0].8",
		"1: JSR $g+0 call, {stack=0}, {hidden=0}",
		"1: MOVE [s1+4].4, [%a7+4].4",
		"1: MOVE [s1+0].4, [%a7+0].4",
		"1: JSR $h+0 call, {stack=8}, {hidden=0}",
		"1: FMOVE [s6+0].8, %fp0.4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const float_return_ir[] = {
		"func $f global (f32 v1) -> f32 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const float_return_expected[] = {
		"0: MOVE [%a6+8].4, [s0+0].4",
		"0: BRA b1",
		"1: FMOVE [s0+0].4, %fp0.4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const struct_float_ir[] = {
		"agg A0 size 4 align 2 leaves 0:f32",
		"func $f global () -> blk A0 {",
		"  slot s0 size 4 align 2 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const struct_float_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v1.4",
		"1: MOVE v1.4, v0.4",
		"1: MOVEA v0.4, v2.4",
		"1: FMOVE [v2+0].4, %fp0.4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const struct_double_ir[] = {
		"agg A0 size 8 align 2 leaves 0:f64",
		"declare func $g",
		"func $f global () -> i32 {",
		"  slot s0 size 8 align 2 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.blk $g() ret A0 [v1]",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const struct_double_hard_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v1.4",
		"1: MOVE v1.4, v0.4",
		"1: JSR $g+0 call, {stack=0}, {hidden=0}",
		"1: MOVEA v0.4, v2.4",
		"1: FMOVE %fp0.4, [v2+0].8",
		"1: MOVEQ $0, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const struct_double_soft_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v1.4",
		"1: MOVE v1.4, v0.4",
		"1: JSR $g+0 call, {stack=0}, {hidden=0}",
		"1: MOVEA v0.4, v2.4",
		"1: MOVE %d0.4, [v2+0].4",
		"1: MOVE %d1.4, [v2+4].4",
		"1: MOVEQ $0, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("moves", moves_ir, "f", 0, 0, moves_expected);
	expect_function_with("float return", float_return_ir, "f", 0, 0, float_return_expected);
	expect_function_with("struct of a float returned", struct_float_ir, "f", 0, 0, struct_float_expected);
	expect_function_with("struct of a double received", struct_double_ir, "f", 0, 0, struct_double_hard_expected);
	expect_function_with("struct of a double received in software", struct_double_ir, "f", 1, 0, struct_double_soft_expected);
}

/* Checks lower soft float moves: with software floating point a float is one register and a double is a pair; they move, return and are passed like integers. */
static void
test_lower_soft_float_moves(void)
{
	static const char *const moves_ir[] = {
		"declare func $g",
		"declare func $h",
		"func $f global (f32 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = const.f32 0x3fc00000",
		"  v4 = const.f64 0x4004000000000000",
		"  v5 = copy.f64 v2",
		"  v6 = load.f32 [$g+0] align 4",
		"  store.f64 [$g+8], v5 align 4",
		"  v7 = call.f64 $h(f64 v5, f32 v1)",
		"  v8 = call.f32 $g()",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const moves_expected[] = {
		"0: MOVE [%a6+8].4, v8.4",
		"0: MOVE [%a6+16].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVE $1069547520, v9.4",
		"1: MOVEQ $0, v2.4",
		"1: MOVE $1074003968, v3.4",
		"1: MOVE v0.4, v4.4",
		"1: MOVE v1.4, v5.4",
		"1: MOVE [$g+0 pcrel].4, v10.4",
		"1: MOVE v4.4, [$g+12 pcrel].4",
		"1: MOVE v5.4, [$g+8 pcrel].4",
		"1: MOVE v4.4, [%a7+4].4",
		"1: MOVE v5.4, [%a7+0].4",
		"1: MOVE v8.4, [%a7+8].4",
		"1: JSR $h+0 call, {stack=12}, {hidden=0}",
		"1: MOVE %d0.4, v7.4",
		"1: MOVE %d1.4, v6.4",
		"1: JSR $g+0 call, {stack=0}, {hidden=0}",
		"1: MOVE %d0.4, v11.4",
		"1: MOVE v7.4, %d0.4",
		"1: MOVE v6.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const double_return_ir[] = {
		"func $f global (f64 v1) -> f64 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const double_return_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: MOVE v1.4, %d0.4",
		"1: MOVE v0.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};

	expect_function_with("moves", moves_ir, "f", 1, 0, moves_expected);
	expect_function_with("double return", double_return_ir, "f", 1, 0, double_return_expected);
}

/* Checks lower runtime calls: the operations the machine lacks become calls before selection, and the selection only passes their arguments and results. */
static void
test_lower_runtime_calls(void)
{
	static const char *const wide_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = sdiv.i64 v1, v2",
		"  v4 = mul.i64 v3, v2",
		"  v5 = shl.i64 v4, v2",
		"  v6 = udiv.i64 v5, 10",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const wide_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: MOVE [%a6+20].4, v2.4",
		"0: MOVE [%a6+16].4, v3.4",
		"0: BRA b1",
		"1: MOVE v0.4, [%a7+4].4",
		"1: MOVE v1.4, [%a7+0].4",
		"1: MOVE v2.4, [%a7+12].4",
		"1: MOVE v3.4, [%a7+8].4",
		"1: JSR $__divdi3+0 call, {stack=16}, {hidden=0}",
		"1: MOVE %d0.4, v5.4",
		"1: MOVE %d1.4, v4.4",
		"1: MOVE v4.4, [%a7+4].4",
		"1: MOVE v5.4, [%a7+0].4",
		"1: MOVE v2.4, [%a7+12].4",
		"1: MOVE v3.4, [%a7+8].4",
		"1: JSR $__muldi3+0 call, {stack=16}, {hidden=0}",
		"1: MOVE %d0.4, v7.4",
		"1: MOVE %d1.4, v6.4",
		"1: MOVE v2.4, v12.4",
		"1: MOVE v6.4, [%a7+4].4",
		"1: MOVE v7.4, [%a7+0].4",
		"1: MOVE v12.4, [%a7+8].4",
		"1: JSR $__ashldi3+0 call, {stack=12}, {hidden=0}",
		"1: MOVE %d0.4, v9.4",
		"1: MOVE %d1.4, v8.4",
		"1: MOVE v8.4, [%a7+4].4",
		"1: MOVE v9.4, [%a7+0].4",
		"1: MOVE $10, [%a7+12].4",
		"1: MOVE $0, [%a7+8].4",
		"1: JSR $__udivdi3+0 call, {stack=16}, {hidden=0}",
		"1: MOVE %d0.4, v11.4",
		"1: MOVE %d1.4, v10.4",
		"1: MOVE v11.4, %d0.4",
		"1: MOVE v10.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const soft_double_ir[] = {
		"func $f global (f64 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = fadd.f64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const soft_double_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: MOVE [%a6+20].4, v2.4",
		"0: MOVE [%a6+16].4, v3.4",
		"0: BRA b1",
		"1: MOVE v0.4, [%a7+4].4",
		"1: MOVE v1.4, [%a7+0].4",
		"1: MOVE v2.4, [%a7+12].4",
		"1: MOVE v3.4, [%a7+8].4",
		"1: JSR $__adddf3+0 call, {stack=16}, {hidden=0}",
		"1: MOVE %d0.4, v5.4",
		"1: MOVE %d1.4, v4.4",
		"1: MOVE v5.4, %d0.4",
		"1: MOVE v4.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};

	expect_function_with("wide division, product and shift", wide_ir, "f", 0, 1, wide_expected);
	expect_function_with("software double addition", soft_double_ir, "f", 1, 1, soft_double_expected);
}

/* Checks lower constant address: an address that is a constant is moved into an address register first. */
static void
test_lower_constant_address(void)
{
	static const char *const constant_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = load.i32 [4096+8] align 4",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: BRA b1",
		"1: MOVEA $4096, v1.4",
		"1: MOVE [v1+8].4, v0.4",
		"1: MOVE v0.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("constant", constant_ir, "f", 0, 0, constant_expected);
}

/* Checks lower refusals: what this selection does not do is reported, naming the function and the operation, and lowering fails. */
static void
test_lower_refusals(void)
{
	static const char *const atomic_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = atomic.load.i32 [v1] seq_cst",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const division_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = sdiv.i64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const product_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = mul.i64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const shift_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = shl.i64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const float_ir[] = {
		"func $f global (f64 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = fadd.f64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const start_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const alignment_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = alloca v1 align 32",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const frame_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = frameaddr",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const return_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = retaddr",
		"  ret v1",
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
	struct fixture fx;
	int status;

	/* The operations that become calls say where the call comes from. */
	expect_refusal("64-bit division", division_ir, "f", 0, "divides 64-bit values by a call");
	expect_refusal("frame address", frame_ir, "f", 0, "__builtin_frame_address is not supported");
	expect_refusal("return address", return_ir, "f", 0, "__builtin_return_address is not supported");
	expect_refusal("64-bit product", product_ir, "f", 0, "multiplies 64-bit values by a call");
	expect_refusal("64-bit variable shift", shift_ir, "f", 0, "variable count by a call");
	expect_refusal("software float addition", float_ir, "f", 1, "software floating point does fadd by a call");

	/* A rotation stays two shifts on this target, so the operation has no form. */
	expect_refusal("rotation", rotate_ir, "f", 0, "m68k has no lowering for the operation rotl");

	/* va_start in a function that does not take "..." is a mistake of the caller. */
	expect_refusal("va_start", start_ir, "f", 0, "not variadic");

	/* An alloca aligned to more than 16 is not rounded for. */
	expect_refusal("alloca alignment", alignment_ir, "f", 0, "aligned to more than 16 bytes");

	/* Position-independent code has no form on this target, whatever the function. */
	fixture_parse(&fx, atomic_ir, 0);
	if (fx.parsed) {
		fx.module.pic = 1;
		fx.ir = fixture_function(&fx, "f");
		cg_func_init(&fx.func, &fx.arena, "f");
		status = m68k_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, -1);
		fx.lowered = 1;
		CHECK(fx.diag.error_count > 0);
	}

	fixture_close(&fx);
}

/* Checks lower frame pointer: a function that moves the stack pointer asks for the frame pointer, and no other does. */
static void
test_lower_frame_pointer(void)
{
	static const char *const plain_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const alloca_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = alloca v1 align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const restore_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  stackrestore v1",
		"  ret v1",
		"}",
		NULL
	};
	struct fixture fx;

	/* A function with a fixed stack needs nothing. */
	fixture_parse(&fx, plain_ir, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered)
		CHECK_U64(fx.func.needs_frame_pointer, 0);

	fixture_close(&fx);

	/* An allocation moves the stack pointer, so the slots must be reached from the frame pointer. */
	fixture_parse(&fx, alloca_ir, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered)
		CHECK_U64(fx.func.needs_frame_pointer, 1);

	fixture_close(&fx);

	/* So does a restore of the stack position. */
	fixture_parse(&fx, restore_ir, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered)
		CHECK_U64(fx.func.needs_frame_pointer, 1);

	fixture_close(&fx);
}

/* Checks lower boundaries: the edges of the ranges the selection chooses forms by: a quick constant, a displacement of 16 bits, a shift count held in the instruction, a table of twelve entries. */
static void
test_lower_boundaries(void)
{
	static const char *const constants_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = const.i32 127",
		"  v2 = const.i32 128",
		"  v3 = const.i32 -128",
		"  v4 = const.i32 -129",
		"  v5 = copy.i32 v4",
		"  v5 = copy.i32 v5",
		"  v6 = add.i32 v1, v2",
		"  v7 = add.i32 v3, v4",
		"  v8 = add.i32 v6, v7",
		"  v8 = add.i32 v8, v8",
		"  v9 = neg.i32 v8",
		"  v10 = not.i32 v9",
		"  ret v10",
		"}",
		NULL
	};
	static const char *const constants_expected[] = {
		"0: BRA b1",
		"1: MOVEQ $127, v0.4",
		"1: MOVE $128, v1.4",
		"1: MOVEQ $-128, v2.4",
		"1: MOVE $-129, v3.4",
		"1: MOVE v3.4, v4.4",
		"1: MOVE v0.4, v5.4",
		"1: ADD v1.4, v5.4",
		"1: MOVE v2.4, v6.4",
		"1: ADD v3.4, v6.4",
		"1: MOVE v5.4, v7.4",
		"1: ADD v6.4, v7.4",
		"1: ADD v7.4, v7.4",
		"1: MOVE v7.4, v8.4",
		"1: NEG v8.4",
		"1: MOVE v8.4, v9.4",
		"1: NOT v9.4",
		"1: MOVE v9.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const pair_constants_ir[] = {
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = zext.i64.i32 127",
		"  v2 = zext.i64.i32 128",
		"  v3 = sext.i64.i32 0xffffff80",
		"  v4 = sext.i64.i32 0xffffff7f",
		"  v5 = add.i64 v1, v2",
		"  v6 = add.i64 v3, v4",
		"  v7 = add.i64 v5, v6",
		"  v7 = add.i64 v7, v7",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const pair_constants_expected[] = {
		"0: BRA b1",
		"1: MOVEQ $127, v0.4",
		"1: MOVEQ $0, v1.4",
		"1: MOVE $128, v2.4",
		"1: MOVEQ $0, v3.4",
		"1: MOVEQ $-128, v4.4",
		"1: MOVEQ $-1, v5.4",
		"1: MOVE $-129, v6.4",
		"1: MOVEQ $-1, v7.4",
		"1: MOVE v0.4, v8.4",
		"1: ADD v2.4, v8.4",
		"1: MOVE v1.4, v9.4",
		"1: ADDX v3.4, v9.4",
		"1: MOVE v4.4, v10.4",
		"1: ADD v6.4, v10.4",
		"1: MOVE v5.4, v11.4",
		"1: ADDX v7.4, v11.4",
		"1: MOVE v8.4, v12.4",
		"1: ADD v10.4, v12.4",
		"1: MOVE v9.4, v13.4",
		"1: ADDX v11.4, v13.4",
		"1: ADD v12.4, v12.4",
		"1: ADDX v13.4, v13.4",
		"1: MOVE v13.4, %d0.4",
		"1: MOVE v12.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const displacement_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = load.i32 [v1+32767] align 2",
		"  v3 = load.i32 [v1+32768] align 2",
		"  v4 = load.i32 [v1-32768] align 2",
		"  v5 = load.i32 [v1-32769] align 2",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const displacement_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v5.4",
		"1: MOVE [v5+32767].4, v1.4",
		"1: MOVEA v0.4, v6.4",
		"1: MOVEA v6.4, v7.4",
		"1: ADD $32768, v7.4",
		"1: MOVE [v7+0].4, v2.4",
		"1: MOVEA v0.4, v8.4",
		"1: MOVE [v8-32768].4, v3.4",
		"1: MOVEA v0.4, v9.4",
		"1: MOVEA v9.4, v10.4",
		"1: ADD $-32769, v10.4",
		"1: MOVE [v10+0].4, v4.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const shift_counts_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = shl.i32 v1, 8",
		"  v3 = lshr.i32 v2, 9",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const shift_counts_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVE v0.4, v1.4",
		"1: LSL $8, v1.4",
		"1: MOVE v1.4, v2.4",
		"1: MOVEQ $9, v3.4",
		"1: LSR v3.4, v2.4",
		"1: MOVE v2.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const pair_shift_count_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = shl.i64 v1, 8",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const pair_shift_count_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: MOVE v0.4, v4.4",
		"1: MOVEQ $24, v5.4",
		"1: LSR v5.4, v4.4",
		"1: MOVE v1.4, v3.4",
		"1: LSL $8, v3.4",
		"1: OR v4.4, v3.4",
		"1: MOVE v0.4, v2.4",
		"1: LSL $8, v2.4",
		"1: MOVE v3.4, %d0.4",
		"1: MOVE v2.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const widened_constants_ir[] = {
		"declare func $g",
		"func $f global (i8 v1) -> void {",
		"b0:",
		"  call.void $g(i8 200, i8 -56)",
		"  v2 = zext.i32.i8 -56",
		"  ret",
		"}",
		NULL
	};
	static const enum ir_ext widened_extensions[2] = { IR_EXT_SIGN, IR_EXT_ZERO };
	static const char *const widened_constants_expected[] = {
		"0: MOVE [%a6+11].1, v0.1",
		"0: BRA b1",
		"1: MOVEQ $-56, v2.4",
		"1: MOVE v2.4, [%a7+0].4",
		"1: MOVE $200, v3.4",
		"1: MOVE v3.4, [%a7+4].4",
		"1: JSR $g+0 call, {stack=8}, {hidden=0}",
		"1: MOVE $200, v1.4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const fill_ir[] = {
		"func $f global (i32 v1, i32 v2) -> void {",
		"b0:",
		"  memset [v1], v2 size 6 align 2",
		"  memset [v1], 128 size 4 align 4",
		"  ret",
		"}",
		NULL
	};
	static const char *const fill_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v2.4",
		"1: MOVE v1.4, v3.4",
		"1: AND $255, v3.4",
		"1: MULS $16843009, v3.4",
		"1: MOVE v3.4, [v2+0].4",
		"1: MOVE v3.2, [v2+4].2",
		"1: MOVEA v0.4, v4.4",
		"1: MOVE $-2139062144, [v4+0].4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const word_result_ir[] = {
		"agg A0 size 4 align 2",
		"func $f global () -> blk A0 {",
		"  slot s0 size 4 align 2 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const word_result_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v1.4",
		"1: MOVE v1.4, v0.4",
		"1: MOVEA v0.4, v2.4",
		"1: MOVE [v2+0].4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const half_result_ir[] = {
		"agg A0 size 2 align 2",
		"func $f global () -> blk A0 {",
		"  slot s0 size 2 align 2 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const half_result_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v1.4",
		"1: MOVE v1.4, v0.4",
		"1: MOVEA v0.4, v2.4",
		"1: MOVE [v2+0].2, %d0.2",
		"1: RTS mask=1",
		NULL
	};
	static const char *const byte_result_ir[] = {
		"agg A0 size 1 align 1",
		"func $f global () -> blk A0 {",
		"  slot s0 size 1 align 1 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const byte_result_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v1.4",
		"1: MOVE v1.4, v0.4",
		"1: MOVEA v0.4, v2.4",
		"1: MOVE [v2+0].1, %d0.1",
		"1: RTS mask=1",
		NULL
	};
	static const char *const double_result_ir[] = {
		"declare func $h",
		"func $f global () -> f64 {",
		"b0:",
		"  v1 = call.f64 $h()",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const double_result_expected[] = {
		"0: BRA b1",
		"1: JSR $h+0 call, {stack=0}, {hidden=0}",
		"1: FMOVE %fp0.4, [s0+0].8",
		"1: FMOVE [s0+0].8, %fp0.4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const constant_false_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  cbr 0, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const constant_false_expected[] = {
		"0: BRA b1",
		"1: BRA b3",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const constant_first_case_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  switch.i32 1 [1: b1, 5: b2] default b3",
		"b1:",
		"  ret 10",
		"b2:",
		"  ret 20",
		"b3:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const constant_first_case_expected[] = {
		"0: BRA b1",
		"1: BRA b2",
		"2: MOVEQ $10, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $20, %d0.4",
		"3: RTS mask=1",
		"4: MOVEQ $0, %d0.4",
		"4: RTS mask=1",
		NULL
	};
	static const char *const not_fused_constant_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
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
	static const char *const not_fused_constant_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: CMP v1.4, v0.4",
		"1: SCC EQ, v2.1",
		"1: AND $1, v2.4",
		"1: BRA b2",
		"2: MOVE v2.4, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $0, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const not_fused_other_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.eq.i32 v1, v2",
		"  cbr v1, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const not_fused_other_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: CMP v1.4, v0.4",
		"1: SCC EQ, v2.1",
		"1: AND $1, v2.4",
		"1: TST v0.4",
		"1: BCC NE, b2",
		"1: BRA b3",
		"2: MOVE v2.4, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $0, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const table_edge_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [0: b1, 1: b2, 5: b1, 11: b2] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		NULL
	};
	static const char *const table_edge_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVE v0.4, v1.4",
		"1: CMP $11, v1.4",
		"1: BCC HI, b4",
		"1: BRA b5",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		"4: MOVEQ $3, %d0.4",
		"4: RTS mask=1",
		"5: LEA $0, v2.4",
		"5: MOVE [v2+v1*4+0].4, v3.4",
		"5: JMP_TABLE [v2+v3*1+0].4, $0",
		"5: JT_TARGET b2",
		"5: JT_TARGET b3",
		"5: JT_TARGET b4",
		"5: JT_TARGET b4",
		"5: JT_TARGET b4",
		"5: JT_TARGET b2",
		"5: JT_TARGET b4",
		"5: JT_TARGET b4",
		"5: JT_TARGET b4",
		"5: JT_TARGET b4",
		"5: JT_TARGET b4",
		"5: JT_TARGET b3",
		NULL
	};
	static const char *const dense_prefix_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [1: b1, 2: b2, 3: b3, 100: b1] default b4",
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
	static const char *const dense_prefix_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: CMP $1, v0.4",
		"1: BCC EQ, b2",
		"1: BRA b6",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		"4: MOVEQ $3, %d0.4",
		"4: RTS mask=1",
		"5: MOVEQ $4, %d0.4",
		"5: RTS mask=1",
		"6: CMP $2, v0.4",
		"6: BCC EQ, b3",
		"6: BRA b7",
		"7: CMP $3, v0.4",
		"7: BCC EQ, b4",
		"7: BRA b8",
		"8: CMP $100, v0.4",
		"8: BCC EQ, b2",
		"8: BRA b5",
		NULL
	};
	static const char *const wide_one_case_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  switch.i64 v1 [7: b1] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const wide_one_case_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: CMP $7, v0.4",
		"1: BCC NE, b3",
		"1: BRA b4",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		"4: CMP $0, v1.4",
		"4: BCC EQ, b2",
		"4: BRA b3",
		NULL
	};
	static const char *const wide_no_case_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  switch.i64 v1 [] default b1",
		"b1:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const wide_no_case_expected[] = {
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: BRA b2",
		"2: MOVEQ $2, %d0.4",
		"2: RTS mask=1",
		NULL
	};
	static const char *const byte_constant_ir[] = {
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = zext.i64.i8 -56",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const byte_constant_expected[] = {
		"0: BRA b1",
		"1: MOVE $200, v0.4",
		"1: MOVEQ $0, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: MOVE v0.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	static const char *const byte_selector_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  switch.i8 -56 [200: b1] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const byte_selector_expected[] = {
		"0: BRA b1",
		"1: BRA b2",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const wide_selector_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  switch.i64 5 [5: b1] default b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const wide_selector_expected[] = {
		"0: BRA b1",
		"1: BRA b2",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const first_register_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = icmp.slt.i32 3, 4",
		"  cbr v1, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const first_register_expected[] = {
		"0: BRA b1",
		"1: MOVEQ $3, v1.4",
		"1: CMP $4, v1.4",
		"1: BCC LT, b2",
		"1: BRA b3",
		"2: MOVEQ $1, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $2, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	expect_function_with("byte constant widened", byte_constant_ir, "f", 0, 0, byte_constant_expected);
	expect_function_with("byte selector", byte_selector_ir, "f", 0, 0, byte_selector_expected);
	expect_function_with("wide selector", wide_selector_ir, "f", 0, 0, wide_selector_expected);
	expect_function_with("first register compare", first_register_ir, "f", 0, 0, first_register_expected);
	expect_function_with("quick constants", constants_ir, "f", 0, 0, constants_expected);
	expect_function_with("pair constants", pair_constants_ir, "f", 0, 0, pair_constants_expected);
	expect_function_with("displacement edges", displacement_ir, "f", 0, 0, displacement_expected);
	expect_function_with("shift counts", shift_counts_ir, "f", 0, 0, shift_counts_expected);
	expect_function_with("pair shift count", pair_shift_count_ir, "f", 0, 0, pair_shift_count_expected);
	expect_function_with("fill", fill_ir, "f", 0, 0, fill_expected);
	expect_function_with("word result", word_result_ir, "f", 0, 0, word_result_expected);
	expect_function_with("half result", half_result_ir, "f", 0, 0, half_result_expected);
	expect_function_with("byte result", byte_result_ir, "f", 0, 0, byte_result_expected);
	expect_function_with("double result", double_result_ir, "f", 0, 0, double_result_expected);
	expect_function_with("false constant", constant_false_ir, "f", 0, 0, constant_false_expected);
	expect_function_with("constant first case", constant_first_case_ir, "f", 0, 0, constant_first_case_expected);
	expect_function_with("compare before a constant branch", not_fused_constant_ir, "f", 0, 0, not_fused_constant_expected);
	expect_function_with("compare before another branch", not_fused_other_ir, "f", 0, 0, not_fused_other_expected);
	expect_function_with("table of twelve entries", table_edge_ir, "f", 0, 0, table_edge_expected);
	expect_function_with("dense start, far end", dense_prefix_ir, "f", 0, 0, dense_prefix_expected);
	expect_function_with("wide one case", wide_one_case_ir, "f", 0, 0, wide_one_case_expected);
	expect_function_with("wide no case", wide_no_case_ir, "f", 0, 0, wide_no_case_expected);

	/* Constants of a call widened by the signedness of their C type, and a constant converted. */
	fixture_parse(&fx, widened_constants_ir, 0);
	if (fx.parsed) {
		set_extensions(&fx, "f", widened_extensions, 2, IR_EXT_NONE);
		fixture_lower(&fx, "f");
	}

	if (fx.lowered) {
		zc_buf_init(&actual);
		zc_buf_init(&expected);
		print_function(&actual, &fx.module, &fx.func);
		join_lines(&expected, widened_constants_expected);
		zc_buf_putc(&expected, 0);
		compare_text("widened constants", (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);
	}

	fixture_close(&fx);
}

/*
 * What the target says about one MIR opcode in its register form: the flags of the first three operands, the
 * registers they must be, and whether the instruction ends a block or is a copy.
 */
struct info_row {
	uint32_t opcode;
	unsigned flags0;
	unsigned flags1;
	unsigned flags2;
	cg_reg fixed0;
	cg_reg fixed1;
	cg_reg fixed2;
	unsigned terminator;
	unsigned copy;
};

/* The rows: one per opcode except the calls and the return, which are checked separately. */
static const struct info_row info_rows[] = {
	{ M68K_MOVE, CG_USE, CG_DEF, 0, 0, 0, 0, 0, 1 },
	{ M68K_MOVEQ, 0, CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_MOVEA, CG_USE, CG_DEF, 0, 0, 0, 0, 0, 1 },
	{ M68K_LEA, 0, CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_PEA, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_CLR, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_ADD, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_ADDX, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_SUB, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_SUBX, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_AND, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_OR, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_EOR, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_NOT, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_NEG, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_NEGX, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_MULS, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_MULU, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_DIVS, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_DIVU, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_DIVSL, CG_USE, CG_DEF, CG_USE | CG_DEF, 0, M68K_D1, 0, 0, 0 },
	{ M68K_DIVUL, CG_USE, CG_DEF, CG_USE | CG_DEF, 0, M68K_D1, 0, 0, 0 },
	{ M68K_LSL, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_LSR, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_ASR, CG_USE, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_EXT, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_EXTB, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_SWAP, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_CMP, CG_USE, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ M68K_CMPA, CG_USE, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ M68K_TST, CG_USE, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_SCC, 0, CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_BCC, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ M68K_BRA, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ M68K_JMP_TABLE, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ M68K_JT_TARGET, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ M68K_LINK, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_UNLK, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_MOVEM, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_ALLOCA_ADDR, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_SP_ADJUST, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_FMOVE, CG_USE, CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_FARITH, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_FNEG, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_FCMP, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ M68K_FBCC, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ M68K_FSCC, 0, CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_FMOVE_FPCR, CG_USE, CG_DEF, 0, 0, 0, 0, 0, 0 },
	{ M68K_CAS, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ M68K_ILLEGAL, 0, 0, 0, 0, 0, 0, 0, 0 }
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

/* Builds an instruction of an opcode whose operands are the virtual registers 0, 1, 2 of 4 bytes. */
static struct cg_inst
make_register_inst(
	uint32_t opcode)
{
	struct cg_inst inst;

	/* Three register operands, which every opcode of the table takes in its register form. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = opcode;
	inst.operand_count = 3;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 4);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE + 1, 4);
	inst.op[2] = cg_opd_reg(CG_VREG_BASE + 2, 4);
	return inst;
}

/* Checks operand info every opcode: the uses, definitions, fixed registers and flags of each MIR opcode. */
static void
test_operand_info_every_opcode(void)
{
	unsigned char seen[M68K_OP_LIMIT];
	struct cg_operand_info info;
	struct cg_inst inst;
	unsigned long failures_before;
	unsigned row;
	unsigned opcode;

	memset(seen, 0, sizeof(seen));

	/* The names table must be in the order of the opcodes. */
	CHECK_STR(opcode_names[M68K_MOVE], "MOVE");
	CHECK_STR(opcode_names[M68K_JMP_TABLE], "JMP_TABLE");
	CHECK_STR(opcode_names[M68K_SP_ADJUST], "SP_ADJUST");
	CHECK_STR(opcode_names[M68K_FMOVE_FPCR], "FMOVE_FPCR");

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
		CHECK_U64(list_length(info.implicit_uses), 0);
		if (check_failures != failures_before)
			printf("  in opcode %s\n", opcode_names[info_rows[row].opcode]);
	}

	/* The three that are not in the table are checked below. */
	seen[M68K_BSR]++;
	seen[M68K_JSR]++;
	seen[M68K_RTS]++;

	/* Every opcode has exactly one description. */
	for (opcode = 1;
	     opcode < M68K_OP_LIMIT;
	     opcode++) {
		if (seen[opcode] != 1)
			printf("  opcode %s is described %u times\n", opcode_names[opcode], (unsigned)seen[opcode]);

		CHECK_U64(seen[opcode], 1);
	}

	/* A move is a copy only between two full-width registers: a move of a byte or a half, to or from memory, or of a constant is no copy. */
	inst = make_register_inst(M68K_MOVE);
	inst.operand_count = 2;
	inst.op[2] = cg_opd_none();
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 1);

	inst.op[0] = cg_opd_mem(CG_VREG_BASE + 1, CG_REG_NONE, 1, 0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	inst.op[0] = cg_opd_imm(5, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	inst.op[0] = cg_opd_reg(CG_VREG_BASE + 1, 2);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 4);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE + 1, 1);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	/* A floating point register is a temporary of one sequence: no flag is set for it. */
	inst = make_register_inst(M68K_FMOVE);
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(M68K_FP0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], 0);
	CHECK_U64(info.flags[1], CG_DEF);
	inst.op[0] = cg_opd_mem(CG_VREG_BASE, CG_REG_NONE, 1, 0, 8);
	inst.op[1] = cg_opd_reg(M68K_FP1, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[1], 0);
	inst.opcode = M68K_FMOVE_FPCR;
	inst.op[0] = cg_opd_reg(M68K_FPCR, 4);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], 0);
	CHECK_U64(info.flags[1], CG_DEF);

	/* A call destroys the caller-saved registers, leaves its result in d0 and d1, and reads nothing but the base of a memory operand. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = M68K_JSR;
	inst.operand_count = 3;
	inst.op[0] = cg_opd_sym(3, 0, CG_REF_CALL);
	inst.op[1] = cg_opd_imm(16, 4);
	inst.op[2] = cg_opd_imm(0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_call, 1);
	CHECK_U64(info.is_terminator, 0);
	CHECK_U64(list_length(info.implicit_uses), 0);
	CHECK_U64(list_length(info.implicit_defs), 2);
	CHECK(list_has(info.implicit_defs, M68K_D0));
	CHECK(list_has(info.implicit_defs, M68K_D1));
	CHECK_U64(list_length(info.clobbers), 6);
	CHECK(list_has(info.clobbers, M68K_D0));
	CHECK(list_has(info.clobbers, M68K_D1));
	CHECK(list_has(info.clobbers, M68K_A0));
	CHECK(list_has(info.clobbers, M68K_A1));
	CHECK(list_has(info.clobbers, M68K_FP0));
	CHECK(list_has(info.clobbers, M68K_FP1));
	CHECK(!list_has(info.clobbers, M68K_D2));
	CHECK(!list_has(info.clobbers, M68K_D7));
	CHECK(!list_has(info.clobbers, M68K_A2));
	CHECK(!list_has(info.clobbers, M68K_A6));
	CHECK(!list_has(info.clobbers, M68K_A7));

	/* A call that is passed a result pointer reads a0. */
	inst.op[2] = cg_opd_imm(1, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 1);
	CHECK(list_has(info.implicit_uses, M68K_A0));

	/* A call through memory reads the base register of it, as any memory operand does. */
	inst.op[0] = cg_opd_mem(CG_VREG_BASE, CG_REG_NONE, 1, 0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], 0);
	CHECK_U64(info.is_call, 1);

	/* A branch to a subroutine is a call too. */
	inst.opcode = M68K_BSR;
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_call, 1);

	/* A return reads the result registers its mask names, and is a terminator. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = M68K_RTS;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_imm(3, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_terminator, 1);
	CHECK_U64(list_length(info.implicit_uses), 2);
	CHECK(list_has(info.implicit_uses, M68K_D0));
	CHECK(list_has(info.implicit_uses, M68K_D1));

	inst.op[0] = cg_opd_imm(1, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 1);
	CHECK(list_has(info.implicit_uses, M68K_D0));

	inst.op[0] = cg_opd_imm(2, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 1);
	CHECK(list_has(info.implicit_uses, M68K_D1));

	inst.op[0] = cg_opd_imm(0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 0);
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

	/* A conditional branch names its target; the branch after it names the other. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = M68K_BCC;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_imm(M68K_CC_NE, 4);
	inst.op[1] = cg_opd_block(7);
	m68k_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 7);

	zc_vec_truncate(&succs, 0);
	inst.opcode = M68K_FBCC;
	m68k_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 7);

	zc_vec_truncate(&succs, 0);
	inst.opcode = M68K_BRA;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_block(9);
	m68k_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 9);

	zc_vec_truncate(&succs, 0);
	inst.opcode = M68K_JT_TARGET;
	inst.op[0] = cg_opd_block(4);
	m68k_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 4);

	/* The jump through a table and the return name nothing themselves. */
	zc_vec_truncate(&succs, 0);
	inst.opcode = M68K_JMP_TABLE;
	m68k_successors(&inst, &succs);
	CHECK_U64(succs.count, 0);
	inst.opcode = M68K_RTS;
	m68k_successors(&inst, &succs);
	CHECK_U64(succs.count, 0);

	/* The flow graph of a lowered switch: the entry goes to the first block, which goes to the default and the table, whose entries go to each case once. */
	fixture_parse(&fx, ir, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		block = cg_block_at(&fx.func, 0);
		CHECK_U64(block->succs.count, 1);
		block = cg_block_at(&fx.func, 1);
		CHECK_U64(block->succs.count, 2);
		block = cg_block_at(&fx.func, 6);
		CHECK_U64(block->succs.count, 4);
		item = zc_vec_at(&block->succs, 0);
		CHECK_U64(*item, 2);
		item = zc_vec_at(&block->succs, 3);
		CHECK_U64(*item, 5);
	}

	fixture_close(&fx);
	zc_vec_free(&succs);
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

/* Checks register classes: the machine description is what the allocator is promised. */
static void
test_register_classes(void)
{
	static const cg_reg data_allocatable[6] = { M68K_D0, M68K_D1, M68K_D2, M68K_D3, M68K_D4, M68K_D5 };
	static const cg_reg data_scratch[2] = { M68K_D6, M68K_D7 };
	static const cg_reg addr_allocatable[4] = { M68K_A0, M68K_A1, M68K_A2, M68K_A3 };
	static const cg_reg addr_scratch[2] = { M68K_A4, M68K_A5 };
	const struct cg_target_ops *ops;
	uint64_t data_saved;
	uint64_t addr_saved;

	data_saved = 0;
	data_saved |= (uint64_t)1 << M68K_D2;
	data_saved |= (uint64_t)1 << M68K_D3;
	data_saved |= (uint64_t)1 << M68K_D4;
	data_saved |= (uint64_t)1 << M68K_D5;
	data_saved |= (uint64_t)1 << M68K_D6;
	data_saved |= (uint64_t)1 << M68K_D7;
	addr_saved = 0;
	addr_saved |= (uint64_t)1 << M68K_A2;
	addr_saved |= (uint64_t)1 << M68K_A3;
	addr_saved |= (uint64_t)1 << M68K_A4;
	addr_saved |= (uint64_t)1 << M68K_A5;

	/* Two classes: the data registers d0 to d5 with d6 and d7 for reloads, the address registers a0 to a3 with a4 and a5 for reloads. */
	ops = &m68k_cg_target_ops;
	CHECK(ops->target == &zc_target_m68k);
	CHECK_U64(ops->class_count, 2);
	CHECK_U64(M68K_CLASS_DATA, 0);
	CHECK_U64(M68K_CLASS_ADDR, 1);
	CHECK_STR(ops->classes[M68K_CLASS_DATA].name, "data");
	CHECK_U64(ops->classes[M68K_CLASS_DATA].spill_size, 4);
	CHECK_U64(ops->classes[M68K_CLASS_DATA].callee_saved, data_saved);
	check_register_list("data allocatable", ops->classes[M68K_CLASS_DATA].allocatable, data_allocatable, 6);
	check_register_list("data scratch", ops->classes[M68K_CLASS_DATA].scratch, data_scratch, 2);
	CHECK_STR(ops->classes[M68K_CLASS_ADDR].name, "addr");
	CHECK_U64(ops->classes[M68K_CLASS_ADDR].spill_size, 4);
	CHECK_U64(ops->classes[M68K_CLASS_ADDR].callee_saved, addr_saved);
	check_register_list("address allocatable", ops->classes[M68K_CLASS_ADDR].allocatable, addr_allocatable, 4);
	check_register_list("address scratch", ops->classes[M68K_CLASS_ADDR].scratch, addr_scratch, 2);
	CHECK(ops->lower_function == m68k_lower_function);
	CHECK(ops->operand_info == m68k_operand_info);
	CHECK(ops->successors == m68k_successors);
	CHECK(ops->spill_code == m68k_spill_code);
	CHECK(ops->finish_frame == m68k_finish_frame);
	CHECK(ops->emit_body == m68k_emit_body);
	CHECK(ops->register_name == m68k_register_name);

	/* The module that asks for the code generator of its target gets this table. */
	CHECK(cg_target_ops_for(ZC_ARCH_M68K) == &m68k_cg_target_ops);
}

/* Counts the virtual registers left in a machine function. */
static unsigned
count_virtual_registers(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned operand_number;
	unsigned count;

	/* Looks at every register operand and every base and index of the function. */
	count = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			for (operand_number = 0;
			     operand_number < inst->operand_count;
			     operand_number++) {
				if (inst->op[operand_number].kind == CG_OPD_REG && cg_reg_is_virtual(inst->op[operand_number].u.reg))
					count++;

				if (inst->op[operand_number].kind == CG_OPD_MEM && cg_reg_is_virtual(inst->op[operand_number].u.mem.base))
					count++;

				if (inst->op[operand_number].kind == CG_OPD_MEM && cg_reg_is_virtual(inst->op[operand_number].u.mem.index))
					count++;
			}
		}
	}

	/* Succeeded: how many. */
	return count;
}

/* Checks lower allocates with target tables: the machine function is accepted by the allocator, which keeps a value across a call in a callee-saved register and a pointer in an address register. */
static void
test_lower_allocates_with_target_tables(void)
{
	static const char *const call_ir[] = {
		"declare func $g",
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = call.i32 $g(i32 v1)",
		"  v3 = add.i32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const pointer_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	struct fixture fx;
	int status;

	/* A value that lives across a call must be in d2, the first callee-saved register, and no virtual register is left. */
	fixture_parse(&fx, call_ir, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		status = cg_allocate(&fx.func, &m68k_cg_target_ops, 0, &fx.diag);
		CHECK_I64(status, 0);
		status = cg_verify(&fx.func, &m68k_cg_target_ops, 1, &fx.diag);
		CHECK_I64(status, 0);
		CHECK_U64(count_virtual_registers(&fx.func), 0);
		CHECK_U64(fx.func.has_calls, 1);
		CHECK_U64(fx.func.used_callee_saved, (uint64_t)1 << M68K_D2);
	}

	fixture_close(&fx);

	/* A function that only loads through a pointer uses the caller-saved address register a0 and saves nothing. */
	fixture_parse(&fx, pointer_ir, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		status = cg_allocate(&fx.func, &m68k_cg_target_ops, 0, &fx.diag);
		CHECK_I64(status, 0);
		status = cg_verify(&fx.func, &m68k_cg_target_ops, 1, &fx.diag);
		CHECK_I64(status, 0);
		CHECK_U64(count_virtual_registers(&fx.func), 0);
		CHECK_U64(fx.func.used_callee_saved, 0);
	}

	fixture_close(&fx);
}

/* Checks every ir opcode covered: every IR operation but the floating ones named here has a lowering test. */
static void
test_every_ir_opcode_covered(void)
{
	unsigned op;
	int excluded;

	/* The floating operations are lowered by the floating point and software-float code, which is tested apart; the bit rotation pass makes rotl only for x86_64 and arm64. */
	for (op = 0;
	     op <= IR_UNREACHABLE;
	     op++) {
		/* Inline assembly is lowered only by x86_64. */
		excluded = (op == IR_ASM);
		switch ((enum ir_op)op) {
		case IR_FRAMEADDR:
		case IR_RETADDR:
		case IR_FADD:
		case IR_FSUB:
		case IR_FMUL:
		case IR_FDIV:
		case IR_FNEG:
		case IR_FCMP:
		case IR_SITOFP:
		case IR_UITOFP:
		case IR_FPTOSI:
		case IR_FPTOUI:
		case IR_FPEXT:
		case IR_FPTRUNC:
		case IR_MULHU:
		case IR_MULHS:
		case IR_ROTL:
			excluded = 1;
			break;

		default:
			break;
		}

		if (excluded)
			continue;

		if (!covered_operations[op])
			printf("  no lowering test for %s\n", ir_op_name((enum ir_op)op));

		CHECK_U64(covered_operations[op], 1);
	}
}

/*
 * A small machine that runs the MIR of a lowered function, before or after register allocation.
 *
 * Its instructions follow the instruction set manual, not the selection: which flags each instruction sets
 * and which it leaves alone (a move leaves X alone, the extended forms read X, the zero flag of an extended
 * form is only ever cleared), which part of a register a byte or a half write changes, how a condition
 * reads the flags, and that the memory is big endian.  The registers start with unrelated values, so a
 * sequence that reads a register it never wrote, or relies on the upper bits of a narrow value, gives a
 * different answer on each run.  The tests below run the lowered form of an IR function on many inputs and
 * compare the result with what C computes for the same operation.
 *
 * Values referenced: [M68KPRM] ADD, ADDX, SUB, SUBX, NEG, NEGX, CMP, MOVE, MOVEQ, LSL, LSR, ASR, EXT, EXTB,
 * Scc, Bcc, DIVS, DIVU, DIVSL, MULS, TST and 3.6 Table 3-19 (the conditional tests).
 */

/* How many functions and how many runs of them the semantic tests have made; main reports them and checks that they ran. */
static unsigned long semantic_functions;
static unsigned long semantic_runs;

/* The size of the machine's memory and where its parts are: arguments above the frame pointer, frame slots, symbols, jump tables. */
#define MACHINE_MEMORY		0x10000U
#define MACHINE_FRAME		0x8000U
#define MACHINE_STACK		0x7800U
#define MACHINE_SLOTS		0x4000U
#define MACHINE_SLOT_SIZE	0x100U
#define MACHINE_SYMBOLS		0x5000U
#define MACHINE_SYMBOL_SIZE	0x100U
#define MACHINE_TABLES		0x6000U
#define MACHINE_TABLE_SIZE	0x400U
#define MACHINE_POINTER		0x3000U
#define MACHINE_TLS_BLOCK	0x1000U
#define MACHINE_TLS_SYMBOL_SIZE	0x20U
#define MACHINE_TLS_BIAS	0x7000U
#define MACHINE_BLOCKS		0x100000U
#define MACHINE_BLOCK_SIZE	0x100U
#define MACHINE_REGISTERS	4096U

/* How far the frame slots and the stack pointer start from a multiple of 4: the tests that need a frame as a caller built by another compiler leaves it (a multiple of 2 only) set them. */
static uint32_t machine_slot_bias;
static uint32_t machine_stack_bias;

/* The bytes the tests that look at memory put at MACHINE_POINTER before a run, and how many; none when the pointer is NULL. */
static const unsigned char *machine_preload;
static unsigned machine_preload_size;

/* The state of the machine: registers by register number (physical and virtual), the flags, the memory and the function being run. */
struct machine {
	uint32_t reg[MACHINE_REGISTERS];
	unsigned x;
	unsigned n;
	unsigned z;
	unsigned v;
	unsigned c;
	unsigned char memory[MACHINE_MEMORY];
	const struct cg_func *func;
	const struct ir_module *module;
	uint64_t state;
	unsigned steps;
	int failed;
};

/* Returns the mask of the low bits of an access of size bytes. */
static uint32_t
machine_mask(
	unsigned size)
{
	/* A full word keeps every bit. */
	if (size >= 4)
		return 0xffffffffU;

	return ((uint32_t)1 << (size * 8)) - 1;
}

/* Returns the sign bit of an access of size bytes. */
static uint32_t
machine_sign(
	unsigned size)
{
	/* The top bit of the width. */
	return (uint32_t)1 << (size * 8 - 1);
}

/* Returns the next pseudo-random value of the machine's generator: the same values on every run. */
static uint32_t
machine_random(
	struct machine *machine)
{
	uint64_t value;

	/* A xorshift generator. */
	value = machine->state;
	value ^= value << 13;
	value ^= value >> 7;
	value ^= value << 17;
	machine->state = value;

	/* Succeeded: the upper half, which mixes best. */
	return (uint32_t)(value >> 32);
}

/* Tells whether a register is an address register: a0 to a7, or a virtual register of the address class. */
static int
machine_is_address(
	const struct machine *machine,
	cg_reg reg)
{
	/* The address registers a0 to a7 are consecutive. */
	if (reg >= M68K_A0 && reg <= M68K_A7)
		return 1;

	/* A virtual register has the class it was made with. */
	if (reg >= CG_VREG_BASE && cg_vreg_class(machine->func, reg) == M68K_CLASS_ADDR)
		return 1;

	return 0;
}

/* Returns the byte address of the memory operand of an instruction: base, index, displacement, and the places the frame slots and symbols are put. */
static uint32_t
machine_address(
	struct machine *machine,
	const struct cg_operand *operand)
{
	uint32_t address;

	/* A frame slot, a symbol or a base register is where the address starts. */
	address = 0;
	if (operand->u.mem.slot >= 0)
		address = MACHINE_SLOTS + MACHINE_SLOT_SIZE * (uint32_t)operand->u.mem.slot + machine_slot_bias;
	else if (operand->u.mem.symbol != 0)
		address = MACHINE_SYMBOLS + MACHINE_SYMBOL_SIZE * (operand->u.mem.symbol - 1);
	else if (operand->u.mem.base != CG_REG_NONE)
		address = machine->reg[operand->u.mem.base];

	/* An index register is a long, scaled. */
	if (operand->u.mem.index != CG_REG_NONE)
		address += machine->reg[operand->u.mem.index] * operand->u.mem.scale;

	address += (uint32_t)operand->u.mem.disp;

	/* Succeeded: the address. */
	return address;
}

/* Reads size bytes of memory, the first byte being the most significant. */
static uint32_t
machine_read_memory(
	struct machine *machine,
	uint32_t address,
	unsigned size)
{
	uint32_t value;
	unsigned number;

	/* An access outside the memory is a mistake of the code under test. */
	if (address + size > MACHINE_MEMORY) {
		machine->failed = 1;
		return 0;
	}

	value = 0;
	for (number = 0;
	     number < size;
	     number++)
		value = (value << 8) | machine->memory[address + number];

	/* Succeeded: the value. */
	return value;
}

/* Writes size bytes of memory, the most significant byte first. */
static void
machine_write_memory(
	struct machine *machine,
	uint32_t address,
	unsigned size,
	uint32_t value)
{
	unsigned number;

	/* An access outside the memory is a mistake of the code under test. */
	if (address + size > MACHINE_MEMORY) {
		machine->failed = 1;
		return;
	}

	for (number = 0;
	     number < size;
	     number++)
		machine->memory[address + number] = (unsigned char)(value >> (8 * (size - 1 - number)));
}

/* Reads one operand as an unsigned value of size bytes; a symbol is its address. */
static uint32_t
machine_read(
	struct machine *machine,
	const struct cg_operand *operand,
	unsigned size)
{
	/* A register holds its low bytes in the width of the access. */
	if (operand->kind == CG_OPD_REG)
		return machine->reg[operand->u.reg] & machine_mask(size);

	/* A constant is its low bytes. */
	if (operand->kind == CG_OPD_IMM)
		return (uint32_t)operand->u.imm & machine_mask(size);

	/* The offset of a thread-local symbol from the thread pointer, as the linker fills it: the symbol's distance from the start of the block less the bias, plus the addend. */
	if (operand->kind == CG_OPD_SYM && operand->u.sym.ref == CG_REF_TLS_LE)
		return MACHINE_TLS_SYMBOL_SIZE * (operand->u.sym.symbol - 1) + (uint32_t)operand->u.sym.addend - MACHINE_TLS_BIAS;

	/* The address of a symbol is a constant of the link. */
	if (operand->kind == CG_OPD_SYM)
		return MACHINE_SYMBOLS + MACHINE_SYMBOL_SIZE * (operand->u.sym.symbol - 1) + (uint32_t)operand->u.sym.addend;

	/* Anything else is memory. */
	if (operand->kind != CG_OPD_MEM) {
		machine->failed = 1;
		return 0;
	}

	return machine_read_memory(machine, machine_address(machine, operand), size);
}

/* Writes one operand: a byte or a half written to a data register keeps the rest of the register. */
static void
machine_write(
	struct machine *machine,
	const struct cg_operand *operand,
	unsigned size,
	uint32_t value)
{
	uint32_t mask;

	/* A write of a data register changes only the bytes it names. */
	if (operand->kind == CG_OPD_REG) {
		if (machine_is_address(machine, operand->u.reg) && size != 4) {
			machine->failed = 1;
			return;
		}

		mask = machine_mask(size);
		machine->reg[operand->u.reg] = (machine->reg[operand->u.reg] & ~mask) | (value & mask);
		return;
	}

	/* Anything else is memory. */
	if (operand->kind != CG_OPD_MEM) {
		machine->failed = 1;
		return;
	}

	machine_write_memory(machine, machine_address(machine, operand), size, value);
}

/* Sets the negative and zero flags from a result of size bytes, and clears the overflow and the carry. */
static void
machine_logic_flags(
	struct machine *machine,
	uint32_t result,
	unsigned size)
{
	/* N is the top bit of the width and Z says the width is all zero; V and C are cleared; X is not touched. */
	machine->n = (result & machine_sign(size)) != 0;
	machine->z = (result & machine_mask(size)) == 0;
	machine->v = 0;
	machine->c = 0;
}

/* Does one addition or subtraction with an optional carry in at a width, and sets N, Z, V, C as the manual says; X is for the caller. */
static uint32_t
machine_add_sub(
	struct machine *machine,
	int subtract,
	uint32_t left,
	uint32_t right,
	unsigned carry_in,
	unsigned size)
{
	uint64_t wide;
	uint32_t result;
	uint32_t mask;
	uint32_t sign;

	mask = machine_mask(size);
	sign = machine_sign(size);
	left &= mask;
	right &= mask;

	/* The sum with its carry out, or the difference with its borrow out. */
	if (subtract) {
		wide = (uint64_t)left - (uint64_t)right - (uint64_t)carry_in;
		result = (uint32_t)wide & mask;
		machine->c = (uint64_t)left < (uint64_t)right + (uint64_t)carry_in;
		machine->v = (((left ^ right) & (left ^ result)) & sign) != 0;
	} else {
		wide = (uint64_t)left + (uint64_t)right + (uint64_t)carry_in;
		result = (uint32_t)wide & mask;
		machine->c = (wide >> (size * 8)) & 1U;
		machine->v = (((left ^ result) & (right ^ result)) & sign) != 0;
	}

	machine->n = (result & sign) != 0;
	machine->z = result == 0;

	/* Succeeded: the result in the width. */
	return result;
}

/* Tells whether a condition code holds for the flags; -1 for a code the machine does not know. */
static int
machine_condition(
	const struct machine *machine,
	unsigned condition)
{
	/* Each code reads the flags as Table 3-19 says. */
	switch (condition) {
	case M68K_CC_T:
		return 1;

	case M68K_CC_F:
		return 0;

	case M68K_CC_HI:
		return machine->c == 0 && machine->z == 0;

	case M68K_CC_LS:
		return machine->c != 0 || machine->z != 0;

	case M68K_CC_CC:
		return machine->c == 0;

	case M68K_CC_CS:
		return machine->c != 0;

	case M68K_CC_NE:
		return machine->z == 0;

	case M68K_CC_EQ:
		return machine->z != 0;

	case M68K_CC_VC:
		return machine->v == 0;

	case M68K_CC_VS:
		return machine->v != 0;

	case M68K_CC_PL:
		return machine->n == 0;

	case M68K_CC_MI:
		return machine->n != 0;

	case M68K_CC_GE:
		return machine->n == machine->v;

	case M68K_CC_LT:
		return machine->n != machine->v;

	case M68K_CC_GT:
		return machine->z == 0 && machine->n == machine->v;

	case M68K_CC_LE:
		return machine->z != 0 || machine->n != machine->v;

	default:
		return -1;
	}
}

/* Shifts a value of a width by a count one bit at a time, as the manual describes, and sets the flags: X and C get the last bit out. */
static uint32_t
machine_shift(
	struct machine *machine,
	uint32_t opcode,
	uint32_t value,
	unsigned count,
	unsigned size)
{
	uint32_t mask;
	uint32_t sign;
	unsigned out;
	unsigned number;

	mask = machine_mask(size);
	sign = machine_sign(size);
	value &= mask;
	out = 0;

	/* One bit at a time. */
	for (number = 0;
	     number < count;
	     number++) {
		if (opcode == M68K_LSL) {
			out = (value & sign) != 0;
			value = (value << 1) & mask;
		} else if (opcode == M68K_LSR) {
			out = value & 1U;
			value >>= 1;
		} else {
			out = value & 1U;
			value = (value >> 1) | (value & sign);
		}
	}

	/* A count of zero clears C and leaves X; any other count puts the last bit out in both. */
	machine->c = 0;
	if (count != 0) {
		machine->c = out;
		machine->x = out;
	}

	machine->n = (value & sign) != 0;
	machine->z = value == 0;
	machine->v = 0;

	/* Succeeded: the shifted value. */
	return value;
}

/* Where a jump table n sits in the memory, and the address of a block: the distance between them is what a table entry holds. */
static uint32_t
machine_table_address(
	uint32_t table)
{
	/* One slot of memory for each table. */
	return MACHINE_TABLES + MACHINE_TABLE_SIZE * table;
}

/* The address of a block of the function: a number the jumps through a table decode. */
static uint32_t
machine_block_address(
	uint32_t block)
{
	/* One range of addresses for each block. */
	return MACHINE_BLOCKS + MACHINE_BLOCK_SIZE * block;
}

/* Reads the nth 32-bit argument word of a call from the outgoing area at the stack pointer. */
static uint32_t
machine_argument(
	struct machine *machine,
	unsigned number)
{
	/* The first argument is at the stack pointer. */
	return machine_read_memory(machine, machine->reg[M68K_A7] + 4 * number, 4);
}

/* Reads a 64-bit argument at a word number: the high word comes first. */
static uint64_t
machine_argument64(
	struct machine *machine,
	unsigned number)
{
	uint64_t high;
	uint64_t low;

	/* Big endian: the high word is at the lower address. */
	high = machine_argument(machine, number);
	low = machine_argument(machine, number + 1);
	return (high << 32) | low;
}

/* Runs the function a call names, written in C: the arguments are read from the stack and the result goes to d0 or d0 and d1. */
static void
machine_call(
	struct machine *machine,
	const char *name)
{
	uint64_t a;
	uint64_t b;
	uint64_t result;
	int wide;

	/* Most functions return 64 bits; the ones that return one word say so. */
	wide = 1;
	result = 0;
	a = 0;
	b = 0;

	/* The functions of the tests, by name. */
	if (strcmp(name, "sum3") == 0) {
		result = (uint32_t)(machine_argument(machine, 0) + 2 * machine_argument(machine, 1) + 3 * machine_argument(machine, 2));
		wide = 0;
	} else if (strcmp(name, "word") == 0) {
		result = machine_argument(machine, 0) + 1;
		wide = 0;
	} else if (strcmp(name, "wide") == 0) {
		a = machine_argument64(machine, 0);
		result = a + 5 * (uint64_t)machine_argument(machine, 2);
	} else if (strcmp(name, "__muldi3") == 0) {
		result = machine_argument64(machine, 0) * machine_argument64(machine, 2);
	} else if (strcmp(name, "__divdi3") == 0) {
		result = (uint64_t)((int64_t)machine_argument64(machine, 0) / (int64_t)machine_argument64(machine, 2));
	} else if (strcmp(name, "__udivdi3") == 0) {
		result = machine_argument64(machine, 0) / machine_argument64(machine, 2);
	} else if (strcmp(name, "__moddi3") == 0) {
		result = (uint64_t)((int64_t)machine_argument64(machine, 0) % (int64_t)machine_argument64(machine, 2));
	} else if (strcmp(name, "__umoddi3") == 0) {
		result = machine_argument64(machine, 0) % machine_argument64(machine, 2);
	} else if (strcmp(name, "__ashldi3") == 0) {
		a = machine_argument64(machine, 0);
		b = machine_argument(machine, 2) & 63U;
		result = a << b;
	} else if (strcmp(name, "__lshrdi3") == 0) {
		a = machine_argument64(machine, 0);
		b = machine_argument(machine, 2) & 63U;
		result = a >> b;
	} else if (strcmp(name, "__ashrdi3") == 0) {
		a = machine_argument64(machine, 0);
		b = machine_argument(machine, 2) & 63U;
		result = (uint64_t)((int64_t)a >> b);
	} else {
		printf("  the machine has no function %s\n", name);
		machine->failed = 1;
		return;
	}

	/* The caller-saved registers are destroyed by the call, and the result is where the convention puts it. */
	machine->reg[M68K_A0] = machine_random(machine);
	machine->reg[M68K_A1] = machine_random(machine);
	if (wide) {
		machine->reg[M68K_D0] = (uint32_t)(result >> 32);
		machine->reg[M68K_D1] = (uint32_t)result;
	} else {
		machine->reg[M68K_D0] = (uint32_t)result;
		machine->reg[M68K_D1] = machine_random(machine);
	}
}

/* Runs one instruction; returns 1 to go on, 0 after a return, and sets the block to jump to when it jumps. */
static int
machine_step(
	struct machine *machine,
	const struct cg_inst *inst,
	uint32_t *next_block,
	int *jumped)
{
	const struct ir_symbol *symbol;
	uint32_t left;
	uint32_t right;
	uint32_t result;
	uint32_t address;
	uint32_t mask;
	uint32_t quotient;
	uint32_t remainder;
	unsigned size;
	unsigned count;
	unsigned carry_in;
	int condition;
	int subtract;

	*jumped = 0;
	size = inst->op[1].size;
	mask = machine_mask(size);

	/* Runs the instruction by its opcode. */
	switch (inst->opcode) {
	case M68K_MOVE:
		/* A move of a width: N and Z from the value, V and C cleared, X untouched. */
		if (inst->op[1].kind == CG_OPD_REG && machine_is_address(machine, inst->op[1].u.reg)) {
			machine->failed = 1;
			break;
		}

		right = machine_read(machine, &inst->op[0], size);
		machine_write(machine, &inst->op[1], size, right);
		machine_logic_flags(machine, right, size);
		break;

	case M68K_MOVEQ:
		/* The constant is sign extended to a long. */
		right = (uint32_t)(int32_t)(int8_t)(inst->op[0].u.imm & 0xff);
		if (inst->op[0].u.imm < -128 || inst->op[0].u.imm > 127)
			machine->failed = 1;

		machine_write(machine, &inst->op[1], 4, right);
		machine_logic_flags(machine, right, 4);
		break;

	case M68K_MOVEA:
		/* A long into an address register, no flags. */
		if (inst->op[1].kind != CG_OPD_REG || !machine_is_address(machine, inst->op[1].u.reg)) {
			machine->failed = 1;
			break;
		}

		right = machine_read(machine, &inst->op[0], 4);
		machine_write(machine, &inst->op[1], 4, right);
		break;

	case M68K_LEA:
		/* The address of a memory operand, or of a jump table. */
		if (inst->op[0].kind == CG_OPD_IMM)
			address = machine_table_address((uint32_t)inst->op[0].u.imm);
		else if (inst->op[0].kind == CG_OPD_MEM)
			address = machine_address(machine, &inst->op[0]);
		else {
			machine->failed = 1;
			break;
		}

		machine_write(machine, &inst->op[1], 4, address);
		break;

	case M68K_ADD:
	case M68K_SUB:
		subtract = inst->opcode == M68K_SUB;
		right = machine_read(machine, &inst->op[0], size);
		left = machine_read(machine, &inst->op[1], size);

		/* An address register takes the whole long and no flags change. */
		if (inst->op[1].kind == CG_OPD_REG && machine_is_address(machine, inst->op[1].u.reg)) {
			if (size != 4) {
				machine->failed = 1;
				break;
			}

			if (subtract)
				result = left - right;
			else
				result = left + right;

			machine_write(machine, &inst->op[1], 4, result);
			break;
		}

		result = machine_add_sub(machine, subtract, left, right, 0, size);
		machine->x = machine->c;
		machine_write(machine, &inst->op[1], size, result);
		break;

	case M68K_ADDX:
	case M68K_SUBX:
		/* The extended forms add or subtract X too; Z is cleared by a nonzero result and kept otherwise; X gets the carry. */
		subtract = inst->opcode == M68K_SUBX;
		right = machine_read(machine, &inst->op[0], size);
		left = machine_read(machine, &inst->op[1], size);
		carry_in = machine->x;
		condition = (int)machine->z;
		result = machine_add_sub(machine, subtract, left, right, carry_in, size);
		machine->z = (unsigned)condition;
		if (result != 0)
			machine->z = 0;

		machine->x = machine->c;
		machine_write(machine, &inst->op[1], size, result);
		break;

	case M68K_CMP:
		/* The flags of the destination minus the source; X untouched. */
		right = machine_read(machine, &inst->op[0], size);
		left = machine_read(machine, &inst->op[1], size);
		machine_add_sub(machine, 1, left, right, 0, size);
		break;

	case M68K_TST:
		right = machine_read(machine, &inst->op[0], inst->op[0].size);
		machine_logic_flags(machine, right, inst->op[0].size);
		break;

	case M68K_AND:
	case M68K_OR:
	case M68K_EOR:
		right = machine_read(machine, &inst->op[0], size);
		left = machine_read(machine, &inst->op[1], size);
		if (inst->opcode == M68K_AND)
			result = left & right;
		else if (inst->opcode == M68K_OR)
			result = left | right;
		else
			result = left ^ right;

		machine_write(machine, &inst->op[1], size, result);
		machine_logic_flags(machine, result, size);
		break;

	case M68K_NOT:
		size = inst->op[0].size;
		result = ~machine_read(machine, &inst->op[0], size);
		machine_write(machine, &inst->op[0], size, result);
		machine_logic_flags(machine, result, size);
		break;

	case M68K_NEG:
		size = inst->op[0].size;
		left = machine_read(machine, &inst->op[0], size);
		result = machine_add_sub(machine, 1, 0, left, 0, size);
		machine->x = machine->c;
		machine_write(machine, &inst->op[0], size, result);
		break;

	case M68K_NEGX:
		size = inst->op[0].size;
		left = machine_read(machine, &inst->op[0], size);
		carry_in = machine->x;
		condition = (int)machine->z;
		result = machine_add_sub(machine, 1, 0, left, carry_in, size);
		machine->z = (unsigned)condition;
		if (result != 0)
			machine->z = 0;

		machine->x = machine->c;
		machine_write(machine, &inst->op[0], size, result);
		break;

	case M68K_MULS:
		/* The low long of the product is the same for either signedness. */
		right = machine_read(machine, &inst->op[0], 4);
		left = machine_read(machine, &inst->op[1], 4);
		result = (uint32_t)((uint64_t)left * (uint64_t)right);
		machine_write(machine, &inst->op[1], 4, result);
		machine_logic_flags(machine, result, 4);
		break;

	case M68K_DIVS:
	case M68K_DIVU:
		/* A 32-bit quotient of a 32-bit dividend; a divisor of zero and an overflow are the code's mistake. */
		right = machine_read(machine, &inst->op[0], 4);
		left = machine_read(machine, &inst->op[1], 4);
		if (right == 0 || (inst->opcode == M68K_DIVS && left == 0x80000000U && right == 0xffffffffU)) {
			machine->failed = 1;
			break;
		}

		if (inst->opcode == M68K_DIVS)
			result = (uint32_t)((int32_t)left / (int32_t)right);
		else
			result = left / right;

		machine_write(machine, &inst->op[1], 4, result);
		machine_logic_flags(machine, result, 4);
		break;

	case M68K_DIVSL:
	case M68K_DIVUL:
		/* The divisor is read first; the remainder is stored, and then the quotient, which wins when the two are the same register. */
		right = machine_read(machine, &inst->op[0], 4);
		left = machine_read(machine, &inst->op[2], 4);
		if (right == 0 || (inst->opcode == M68K_DIVSL && left == 0x80000000U && right == 0xffffffffU)) {
			machine->failed = 1;
			break;
		}

		if (inst->opcode == M68K_DIVSL) {
			quotient = (uint32_t)((int32_t)left / (int32_t)right);
			remainder = (uint32_t)((int32_t)left % (int32_t)right);
		} else {
			quotient = left / right;
			remainder = left % right;
		}

		machine_write(machine, &inst->op[1], 4, remainder);
		machine_write(machine, &inst->op[2], 4, quotient);
		machine_logic_flags(machine, quotient, 4);
		break;

	case M68K_LSL:
	case M68K_LSR:
	case M68K_ASR:
		/* A count is an immediate of 1 to 8 or a register, taken modulo 64. */
		if (inst->op[0].kind == CG_OPD_IMM) {
			count = (unsigned)inst->op[0].u.imm;
			if (count < 1 || count > 8)
				machine->failed = 1;
		} else {
			count = machine_read(machine, &inst->op[0], 4) & 63U;
		}

		left = machine_read(machine, &inst->op[1], size);
		result = machine_shift(machine, inst->opcode, left, count, size);
		machine_write(machine, &inst->op[1], size, result);
		break;

	case M68K_EXT:
	case M68K_EXTB:
		/* The sign of the word or the byte spreads to the whole long. */
		left = machine_read(machine, &inst->op[0], 4);
		if (inst->opcode == M68K_EXT)
			result = (uint32_t)(int32_t)(int16_t)left;
		else
			result = (uint32_t)(int32_t)(int8_t)left;

		machine_write(machine, &inst->op[0], 4, result);
		machine_logic_flags(machine, result, 4);
		break;

	case M68K_SCC:
		/* The byte is all ones when the condition holds and zero otherwise; no flag changes. */
		condition = machine_condition(machine, (unsigned)inst->op[0].u.imm);
		if (condition < 0)
			machine->failed = 1;

		result = 0;
		if (condition > 0)
			result = 0xffU;

		machine_write(machine, &inst->op[1], 1, result);
		break;

	case M68K_BCC:
		condition = machine_condition(machine, (unsigned)inst->op[0].u.imm);
		if (condition < 0)
			machine->failed = 1;

		if (condition > 0) {
			*next_block = inst->op[1].u.block;
			*jumped = 1;
		}
		break;

	case M68K_BRA:
		*next_block = inst->op[0].u.block;
		*jumped = 1;
		break;

	case M68K_JMP_TABLE:
		/* The jump goes to the address the table base and the entry add up to, which is the address of a block. */
		address = machine_address(machine, &inst->op[0]);
		if (address < MACHINE_BLOCKS || (address - MACHINE_BLOCKS) % MACHINE_BLOCK_SIZE != 0 ||
		    (address - MACHINE_BLOCKS) / MACHINE_BLOCK_SIZE >= cg_block_count(machine->func)) {
			machine->failed = 1;
			break;
		}

		*next_block = (address - MACHINE_BLOCKS) / MACHINE_BLOCK_SIZE;
		*jumped = 1;
		break;

	case M68K_JSR:
		/* The call that reads the thread pointer leaves it in a0 and d0, as the runtime's function does, and destroys the other caller-saved registers. */
		if (inst->op[0].kind == CG_OPD_MEM && inst->op[0].u.mem.symbol == 0 && inst->op[0].u.mem.ref == CG_REF_TLS_LE) {
			machine->reg[M68K_A0] = MACHINE_TLS_BLOCK + MACHINE_TLS_BIAS;
			machine->reg[M68K_D0] = MACHINE_TLS_BLOCK + MACHINE_TLS_BIAS;
			machine->reg[M68K_A1] = machine_random(machine);
			machine->reg[M68K_D1] = machine_random(machine);
			break;
		}

		/* A call to a function of the machine; the callee's own name is the name of the symbol. */
		if (inst->op[0].kind != CG_OPD_SYM) {
			machine->failed = 1;
			break;
		}

		symbol = ir_symbol_at(machine->module, inst->op[0].u.sym.symbol - 1);
		machine_call(machine, symbol->name);
		break;

	case M68K_ALLOCA_ADDR:
		machine_write(machine, &inst->op[0], 4, machine->reg[M68K_A7]);
		break;

	case M68K_CAS:
		/* Dc and Du are data registers and the memory is reached through a register, never relative to the program counter. */
		if (inst->op[0].kind != CG_OPD_REG || inst->op[1].kind != CG_OPD_REG || inst->op[2].kind != CG_OPD_MEM ||
		    inst->op[2].u.mem.symbol != 0 || machine_is_address(machine, inst->op[0].u.reg) ||
		    machine_is_address(machine, inst->op[1].u.reg) || inst->op[0].size != inst->op[1].size || inst->op[0].size != inst->op[2].size) {
			machine->failed = 1;
			break;
		}

		/* The flags are those of the memory minus Dc; equal memory takes Du, and any other memory goes to Dc. */
		size = inst->op[0].size;
		left = machine_read(machine, &inst->op[2], size);
		right = machine_read(machine, &inst->op[0], size);
		machine_add_sub(machine, 1, left, right, 0, size);
		if (machine->z)
			machine_write(machine, &inst->op[2], size, machine_read(machine, &inst->op[1], size));
		else
			machine_write(machine, &inst->op[0], size, left);

		break;

	case M68K_RTS:
		return 0;

	default:
		machine->failed = 1;
		break;
	}

	/* Succeeded: the next instruction. */
	(void)mask;
	return 1;
}

/* Fills the jump tables of the function: the entry of each is the distance from the table to the block it names. */
static void
machine_load_tables(
	struct machine *machine)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t table;
	uint32_t entry;
	uint32_t target;

	/* Walks every block; a jump through a table is followed by its entries. */
	for (block_number = 0;
	     block_number < cg_block_count(machine->func);
	     block_number++) {
		block = cg_block_at(machine->func, block_number);
		table = 0;
		entry = 0;
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode == M68K_JMP_TABLE) {
				table = (uint32_t)inst->op[1].u.imm;
				entry = 0;
				continue;
			}

			if (inst->opcode != M68K_JT_TARGET)
				continue;

			target = machine_block_address(inst->op[0].u.block);
			machine_write_memory(machine, machine_table_address(table) + 4 * entry, 4, target - machine_table_address(table));
			entry++;
		}
	}
}

/* Runs a function on the argument words (the first word at the lowest address) and returns d0 and d1, or sets the failure. */
static uint64_t
machine_run(
	struct machine *machine,
	const struct cg_func *func,
	const struct ir_module *module,
	const uint32_t *words,
	unsigned word_count,
	uint64_t seed)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t next_block;
	unsigned number;
	int jumped;
	int going;

	/* Starts with every register unrelated to the next one, and the flags too, so that nothing can lean on a value nobody wrote. */
	memset(machine, 0, sizeof(*machine));
	machine->state = seed | 1U;
	for (number = 0;
	     number < MACHINE_REGISTERS;
	     number++)
		machine->reg[number] = machine_random(machine);

	machine->x = machine_random(machine) & 1U;
	machine->n = machine_random(machine) & 1U;
	machine->z = machine_random(machine) & 1U;
	machine->v = machine_random(machine) & 1U;
	machine->c = machine_random(machine) & 1U;
	machine->func = func;
	machine->module = module;

	/* The frame pointer and the stack pointer, the arguments above the return address, and the tables of the function. */
	machine->reg[M68K_A6] = MACHINE_FRAME;
	machine->reg[M68K_A7] = MACHINE_STACK + machine_stack_bias;
	for (number = 0;
	     number < word_count;
	     number++)
		machine_write_memory(machine, MACHINE_FRAME + 8 + 4 * number, 4, words[number]);

	machine_load_tables(machine);

	/* The memory the function is given to work on. */
	if (machine_preload != NULL)
		memcpy(machine->memory + MACHINE_POINTER, machine_preload, machine_preload_size);

	/* Follows the jumps from the entry block until a return. */
	block_number = 0;
	going = 1;
	while (going && !machine->failed && machine->steps < 100000) {
		block = cg_block_at(func, block_number);
		jumped = 0;
		next_block = 0;
		for (inst_number = 0;
		     inst_number < cg_inst_count(block) && going && !jumped && !machine->failed;
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			going = machine_step(machine, inst, &next_block, &jumped);
			machine->steps++;
		}

		if (jumped)
			block_number = next_block;
		else if (going)
			machine->failed = 1;
	}

	if (machine->steps >= 100000)
		machine->failed = 1;

	/* Succeeded: the result registers. */
	return ((uint64_t)machine->reg[M68K_D0] << 32) | machine->reg[M68K_D1];
}

/* One input value, written as its two halves so that the table holds no 64-bit constant. */
struct sample {
	uint32_t high;
	uint32_t low;
};

/* The input values every function is run on: the edges of 32 and 64 bits and a few ordinary ones. */
static const struct sample sample_values[] = {
	{ 0x00000000UL, 0x00000000UL }, { 0x00000000UL, 0x00000001UL }, { 0x00000000UL, 0x00000002UL }, { 0x00000000UL, 0x00000005UL },
	{ 0x00000000UL, 0x0000007fUL }, { 0x00000000UL, 0x00000080UL }, { 0x00000000UL, 0x000000ffUL }, { 0x00000000UL, 0x00007fffUL },
	{ 0x00000000UL, 0x00008000UL }, { 0x00000000UL, 0x0000ffffUL }, { 0x00000000UL, 0x7fffffffUL }, { 0x00000000UL, 0x80000000UL },
	{ 0x00000000UL, 0xffffffffUL }, { 0x00000001UL, 0x00000000UL }, { 0x00000001UL, 0x00000001UL }, { 0x00000001UL, 0xffffffffUL },
	{ 0x7fffffffUL, 0x00000000UL }, { 0x7fffffffUL, 0xffffffffUL }, { 0x80000000UL, 0x00000000UL }, { 0x80000000UL, 0x00000001UL },
	{ 0xffffffffUL, 0x00000000UL }, { 0xffffffffUL, 0x80000000UL }, { 0xffffffffUL, 0xfffffffeUL }, { 0xffffffffUL, 0xffffffffUL },
	{ 0x12345678UL, 0x9abcdef0UL }, { 0xfedcba98UL, 0x76543210UL }, { 0x00000000UL, 0xdeadbeefUL }, { 0xcafebabeUL, 0x00000001UL }
};

/* Joins the two halves of a sample into one value. */
static uint64_t
sample_value(
	const struct sample *sample)
{
	/* The high half above the low one. */
	return ((uint64_t)sample->high << 32) | (uint64_t)sample->low;
}

/* Returns the mask of the low bits of a width. */
static uint64_t
sim_mask(
	unsigned bits)
{
	/* A full-width value keeps every bit. */
	if (bits >= 64)
		return ~(uint64_t)0;

	return ((uint64_t)1 << bits) - 1;
}

/* Returns a value of a width as a signed 64-bit number. */
static int64_t
sim_signed(
	uint64_t value,
	unsigned bits)
{
	uint64_t sign;

	/* A full-width value is its own signed form. */
	if (bits >= 64)
		return (int64_t)value;

	/* Extends the top bit of the width. */
	value &= sim_mask(bits);
	sign = (uint64_t)1 << (bits - 1);
	if ((value & sign) != 0)
		return (int64_t)value - (int64_t)((uint64_t)1 << bits);

	return (int64_t)value;
}

/* Writes a 64-bit value as 16 hex digits into a buffer of at least 17 bytes, for a failure report. */
static const char *
sim_text(
	char *buffer,
	uint64_t value)
{
	/* Two halves of eight digits each, since the formats of this tree stop at long. */
	sprintf(buffer, "%08lx%08lx", (unsigned long)(value >> 32), (unsigned long)(value & 0xffffffffU));
	return buffer;
}

/* Returns the next pseudo-random value of a generator that is a pure function of its state. */
static uint64_t
sim_random(
	uint64_t *state)
{
	uint64_t value;

	/* A xorshift generator: the same inputs on every run. */
	value = *state;
	value ^= value << 13;
	value ^= value >> 7;
	value ^= value << 17;
	*state = value;

	/* Succeeded: the next value. */
	return value;
}

/*
 * One function the semantic tests run: its IR text, the types of its arguments and result, what C computes for it
 * and how it is lowered.
 */
struct sim_job {
	const char *name;
	const char *text;
	int soft;				/* software floating point */
	int lower;				/* run the lowering of runtime operations first */
	unsigned argument_count;
	unsigned argument_bits[4];
	unsigned result_bits;
	const enum ir_ext *extensions;		/* the extension of the arguments of the first call, or NULL */
	unsigned extension_count;
	enum ir_ext result_extension;
	int allocate;				/* run the allocated form as well */
	int (*reference)(const void *context, const uint64_t *arguments, uint64_t *result);
	const void *context;
	int (*check_memory)(const struct machine *machine, const uint64_t *arguments);
	int uses_pointer;			/* the first argument is the address of the machine's data */
	const uint64_t *values0;		/* the values of the first argument to run, instead of the samples */
	unsigned value_count0;
};

/* Fills the argument words of one input: a 64-bit value is two words with the high one first, a narrower one is one word whose upper bits are junk. */
static unsigned
sim_arguments(
	uint32_t *words,
	unsigned bits,
	uint64_t value,
	uint64_t *state)
{
	uint32_t junk;

	/* A 64-bit value is its two halves, the high one first (the lower address). */
	if (bits == 64) {
		words[0] = (uint32_t)(value >> 32);
		words[1] = (uint32_t)value;
		return 2;
	}

	/* A narrower value is in the low bits of a word; the caller leaves the rest undefined. */
	junk = (uint32_t)sim_random(state);
	if (bits < 32)
		words[0] = (uint32_t)(value & sim_mask(bits)) | (junk & ~(uint32_t)sim_mask(bits));
	else
		words[0] = (uint32_t)value;

	return 1;
}

/* Runs the lowered function once on a set of arguments, in the form it is in, and compares the result with the reference. */
static void
sim_run_once(
	const struct sim_job *job,
	struct fixture *fx,
	struct machine *machine,
	const uint64_t *arguments,
	uint64_t *state,
	const char *form,
	int *failed)
{
	uint32_t words[8];
	uint64_t expected;
	uint64_t actual;
	unsigned count;
	unsigned number;
	unsigned seed_number;
	char text_a[20];
	char text_b[20];
	char text_got[20];
	char text_want[20];
	int valid;

	/* What C computes; an input the operation traps on is skipped. */
	valid = job->reference(job->context, arguments, &expected);
	if (!valid)
		return;

	/* The arguments as the caller leaves them on the stack. */
	count = 0;
	for (number = 0;
	     number < job->argument_count;
	     number++)
		count += sim_arguments(words + count, job->argument_bits[number], arguments[number], state);

	/* Runs the function; the machine's registers start from a seed that changes with every run. */
	seed_number = (unsigned)sim_random(state);
	actual = machine_run(machine, &fx->func, &fx->module, words, count, ((uint64_t)seed_number << 32) | 0x9e3779b9UL);
	semantic_runs++;
	if (machine->failed) {
		printf("  the machine failed on %s (%s), inputs %s %s\n", job->name, form, sim_text(text_a, arguments[0]), sim_text(text_b, arguments[1]));
		CHECK(0);
		*failed = 1;
		return;
	}

	/* The result registers, cut to the width of the result. */
	if (job->result_bits < 64)
		actual = (actual >> 32) & sim_mask(job->result_bits);

	if (actual != (expected & sim_mask(job->result_bits))) {
		printf("  %s (%s): inputs %s %s: got %s, expected %s\n", job->name, form, sim_text(text_a, arguments[0]), sim_text(text_b, arguments[1]),
		       sim_text(text_got, actual), sim_text(text_want, expected & sim_mask(job->result_bits)));
		CHECK(actual == (expected & sim_mask(job->result_bits)));
		*failed = 1;
		return;
	}

	/* The memory the function wrote, when the job looks at it. */
	if (job->check_memory != NULL) {
		valid = job->check_memory(machine, arguments);
		if (!valid) {
			printf("  %s (%s): the memory is wrong after inputs %s %s\n", job->name, form, sim_text(text_a, arguments[0]), sim_text(text_b, arguments[1]));
			CHECK(0);
			*failed = 1;
		}
	}
}

/* Runs one job on many inputs, as lowered and (when the job says) as allocated, and compares every result with the reference. */
static void
sim_run_job(
	const struct sim_job *job)
{
	struct fixture fx;
	struct machine *machine;
	const char *lines[2];
	uint64_t state;
	uint64_t arguments[4];
	unsigned long failures_before;
	unsigned total;
	unsigned limit;
	unsigned input;
	unsigned form;
	unsigned number;
	unsigned first;
	unsigned second;
	unsigned third;
	int status;
	int failed;

	/* The function's text, as the module reads it. */
	lines[0] = job->text;
	lines[1] = NULL;
	fixture_parse(&fx, lines, job->soft);
	if (fx.parsed && job->lower) {
		status = ir_lower_run(&fx.module);
		CHECK_I64(status, 0);
		if (status != 0)
			fx.parsed = 0;
	}

	if (fx.parsed && job->extensions != NULL) {
		set_extensions(&fx, "f", job->extensions, job->extension_count, job->result_extension);
	} else if (fx.parsed && job->result_extension != IR_EXT_NONE) {
		set_extensions(&fx, "f", NULL, 0, job->result_extension);
	}

	if (fx.parsed)
		fixture_lower(&fx, "f");

	machine = malloc(sizeof(*machine));
	CHECK(machine != NULL);
	if (machine == NULL) {
		fixture_close(&fx);
		return;
	}

	semantic_functions++;
	failures_before = check_failures;
	total = (unsigned)(sizeof(sample_values) / sizeof(sample_values[0]));
	failed = 0;

	/* The lowered form first, and the allocated form after it. */
	for (form = 0;
	     form < 2 && fx.lowered && !failed;
	     form++) {
		if (form == 1) {
			if (!job->allocate)
				break;

			status = cg_allocate(&fx.func, &m68k_cg_target_ops, 0, &fx.diag);
			CHECK_I64(status, 0);
			if (status != 0) {
				show_log(fx.log);
				break;
			}

			status = cg_verify(&fx.func, &m68k_cg_target_ops, 1, &fx.diag);
			CHECK_I64(status, 0);
			if (status != 0)
				break;
		}

		state = ((uint64_t)0x9e3779b9UL << 32) | (uint64_t)0x7f4a7c15UL;
		limit = total * total + 64;
		if (job->values0 != NULL)
			limit = job->value_count0;

		for (input = 0;
		     input < limit && check_failures == failures_before;
		     input++) {
			/* Two arguments run every pair of sample values and then some pseudo-random ones; one argument runs each value once. */
			for (number = 0;
			     number < 4;
			     number++)
				arguments[number] = 0;

			first = input / total;
			second = input % total;
			third = 0;
			if (job->values0 != NULL) {
				arguments[0] = job->values0[input];
				for (number = 1;
				     number < job->argument_count && number < 4;
				     number++)
					arguments[number] = sim_random(&state);
			} else if (input < total * total) {
				if (job->argument_count < 2 && second != 0)
					continue;

				arguments[0] = sample_value(&sample_values[first]);
				arguments[1] = sample_value(&sample_values[second]);
				arguments[2] = sample_value(&sample_values[third]);
			} else {
				for (number = 0;
				     number < job->argument_count && number < 4;
				     number++)
					arguments[number] = sim_random(&state);
			}

			if (job->uses_pointer)
				arguments[0] = MACHINE_POINTER;

			sim_run_once(job, &fx, machine, arguments, &state, form == 0 ? "lowered" : "allocated", &failed);
			if (failed)
				break;
		}
	}

	free(machine);
	fixture_close(&fx);
}

/* The kinds of function the semantic tests build. */
enum sim_kind {
	SIM_BINARY,		/* result = a op b, both of the type */
	SIM_UNARY,		/* result = op a */
	SIM_SHIFT,		/* result = a shifted by a constant count */
	SIM_COMPARE,		/* result = a cond b, as 0 or 1 */
	SIM_COMPARE_BRANCH,	/* the same, through a branch on the comparison */
	SIM_COMPARE_CONSTANT,	/* the comparison with a constant second operand */
	SIM_COMPARE_FIRST,	/* the comparison with a constant first operand */
	SIM_CONVERT		/* result = convert a */
};

/* The operations the semantic tests run, each with the reference C computes. */
enum sim_op {
	SO_ADD, SO_SUB, SO_AND, SO_OR, SO_XOR, SO_MUL, SO_SDIV, SO_UDIV, SO_SREM, SO_UREM,
	SO_NEG, SO_NOT, SO_SHL, SO_LSHR, SO_ASHR,
	SO_COMPARE, SO_SEXT, SO_ZEXT, SO_TRUNC
};

/* One function the semantic tests build: its kind, its operation and the widths of its types. */
struct sim_spec {
	enum sim_kind kind;
	enum sim_op op;
	const char *name;		/* the IR name of the operation, "add", "icmp", "sext" */
	unsigned bits;			/* the width of the operands (the source of a conversion) */
	unsigned to_bits;		/* the width of the result of a conversion */
	enum ir_cond cond;		/* a comparison */
	unsigned count;			/* a shift by a constant */
	int variable_count;		/* a shift by a count in a register, masked to the width */
	uint64_t constant;		/* the constant operand of a comparison */
	int lower;			/* run the lowering of runtime operations first */
};

/* Computes what the IR operation of a spec means on two inputs, as C does: 1 with the result, or 0 for an input the operation traps on. */
static int
sim_reference(
	const void *context,
	const uint64_t *arguments,
	uint64_t *result)
{
	const struct sim_spec *spec;
	uint64_t a;
	uint64_t b;
	uint64_t mask;
	uint64_t ua;
	uint64_t ub;
	int64_t sa;
	int64_t sb;
	unsigned count;
	int truth;

	spec = context;
	a = arguments[0];
	b = arguments[1];
	if (spec->kind == SIM_COMPARE_CONSTANT)
		b = spec->constant;

	if (spec->kind == SIM_COMPARE_FIRST) {
		b = a;
		a = spec->constant;
	}

	mask = sim_mask(spec->bits);
	ua = a & mask;
	ub = b & mask;
	sa = sim_signed(a, spec->bits);
	sb = sim_signed(b, spec->bits);
	count = spec->count;
	if (spec->variable_count)
		count = (unsigned)(ub & (spec->bits - 1));

	/* The operation, on the values as the width holds them. */
	switch (spec->op) {
	case SO_ADD:
		*result = ua + ub;
		break;

	case SO_SUB:
		*result = ua - ub;
		break;

	case SO_AND:
		*result = ua & ub;
		break;

	case SO_OR:
		*result = ua | ub;
		break;

	case SO_XOR:
		*result = ua ^ ub;
		break;

	case SO_MUL:
		*result = ua * ub;
		break;

	case SO_SDIV:
	case SO_SREM:
		/* A zero divisor and the most negative value divided by -1 trap. */
		if (sb == 0)
			return 0;

		if (sb == -1 && sa == sim_signed((uint64_t)1 << (spec->bits - 1), spec->bits))
			return 0;

		if (spec->op == SO_SDIV)
			*result = (uint64_t)(sa / sb);
		else
			*result = (uint64_t)(sa % sb);
		break;

	case SO_UDIV:
	case SO_UREM:
		if (ub == 0)
			return 0;

		if (spec->op == SO_UDIV)
			*result = ua / ub;
		else
			*result = ua % ub;
		break;

	case SO_NEG:
		*result = (uint64_t)0 - ua;
		break;

	case SO_NOT:
		*result = ~ua;
		break;

	case SO_SHL:
		*result = ua << count;
		break;

	case SO_LSHR:
		*result = ua >> count;
		break;

	case SO_ASHR:
		*result = (uint64_t)(sa >> count);
		break;

	case SO_COMPARE:
		truth = 0;
		switch (spec->cond) {
		case IR_EQ:
			truth = ua == ub;
			break;

		case IR_NE:
			truth = ua != ub;
			break;

		case IR_SLT:
			truth = sa < sb;
			break;

		case IR_SLE:
			truth = sa <= sb;
			break;

		case IR_SGT:
			truth = sa > sb;
			break;

		case IR_SGE:
			truth = sa >= sb;
			break;

		case IR_ULT:
			truth = ua < ub;
			break;

		case IR_ULE:
			truth = ua <= ub;
			break;

		case IR_UGT:
			truth = ua > ub;
			break;

		default:
			truth = ua >= ub;
			break;
		}

		*result = (uint64_t)truth;
		return 1;

	case SO_SEXT:
		*result = (uint64_t)sa & sim_mask(spec->to_bits);
		return 1;

	case SO_ZEXT:
		*result = ua;
		return 1;

	default:
		*result = ua & sim_mask(spec->to_bits);
		return 1;
	}

	/* The result is held in the width of the type. */
	*result &= mask;
	return 1;
}

/* Writes the IR text of a function of a spec into a buffer. */
static void
sim_build(
	struct zc_buf *text,
	const struct sim_spec *spec)
{
	static const char *const condition_words[10] = {
		"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"
	};
	const char *name;
	unsigned bits;
	uint64_t constant;

	name = spec->name;
	bits = spec->bits;
	constant = spec->constant & sim_mask(bits);

	/* Writes the function by its kind. */
	switch (spec->kind) {
	case SIM_BINARY:
		zc_buf_printf(text, "func $f global (i%u v1, i%u v2) -> i%u {\nb0:\n", bits, bits, bits);
		if (spec->variable_count) {
			zc_buf_printf(text, "  v3 = and.i%u v2, %u\n", bits, bits - 1);
			zc_buf_printf(text, "  v4 = %s.i%u v1, v3\n  ret v4\n}\n", name, bits);
		} else {
			zc_buf_printf(text, "  v3 = %s.i%u v1, v2\n  ret v3\n}\n", name, bits);
		}
		break;

	case SIM_UNARY:
		zc_buf_printf(text, "func $f global (i%u v1) -> i%u {\nb0:\n  v2 = %s.i%u v1\n  ret v2\n}\n", bits, bits, name, bits);
		break;

	case SIM_SHIFT:
		zc_buf_printf(text, "func $f global (i%u v1) -> i%u {\nb0:\n  v2 = %s.i%u v1, %u\n  ret v2\n}\n", bits, bits, name, bits, spec->count);
		break;

	case SIM_COMPARE:
		zc_buf_printf(text, "func $f global (i%u v1, i%u v2) -> i32 {\nb0:\n  v3 = icmp.%s.i%u v1, v2\n  ret v3\n}\n", bits, bits, condition_words[spec->cond], bits);
		break;

	case SIM_COMPARE_BRANCH:
		zc_buf_printf(text, "func $f global (i%u v1, i%u v2) -> i32 {\nb0:\n  v3 = icmp.%s.i%u v1, v2\n  cbr v3, b1, b2\nb1:\n  ret 1\nb2:\n  ret 0\n}\n", bits, bits, condition_words[spec->cond], bits);
		break;

	case SIM_COMPARE_CONSTANT:
		zc_buf_printf(text, "func $f global (i%u v1) -> i32 {\nb0:\n  v2 = icmp.%s.i%u v1, 0x%08lx%08lx\n  ret v2\n}\n", bits, condition_words[spec->cond], bits, (unsigned long)(constant >> 32), (unsigned long)(constant & 0xffffffffU));
		break;

	case SIM_COMPARE_FIRST:
		zc_buf_printf(text, "func $f global (i%u v1) -> i32 {\nb0:\n  v2 = icmp.%s.i%u 0x%08lx%08lx, v1\n  ret v2\n}\n", bits, condition_words[spec->cond], bits, (unsigned long)(constant >> 32), (unsigned long)(constant & 0xffffffffU));
		break;

	default:
		zc_buf_printf(text, "func $f global (i%u v1) -> i%u {\nb0:\n  v2 = %s.i%u.i%u v1\n  ret v2\n}\n", bits, spec->to_bits, name, spec->to_bits, bits);
		break;
	}

	zc_buf_putc(text, 0);
}

/* Runs one spec on many inputs and compares every result with the reference. */
static void
sim_run_spec(
	const struct sim_spec *spec)
{
	struct sim_job job;
	struct zc_buf text;

	/* The function's text and the widths of its arguments and result. */
	zc_buf_init(&text);
	sim_build(&text, spec);
	memset(&job, 0, sizeof(job));
	job.name = spec->name;
	job.text = (const char *)text.data;
	job.reference = sim_reference;
	job.context = spec;
	job.lower = spec->lower;
	job.argument_count = 1;
	if (spec->kind == SIM_BINARY || spec->kind == SIM_COMPARE || spec->kind == SIM_COMPARE_BRANCH)
		job.argument_count = 2;

	job.argument_bits[0] = spec->bits;
	job.argument_bits[1] = spec->bits;
	job.result_bits = spec->bits;
	if (spec->kind == SIM_COMPARE || spec->kind == SIM_COMPARE_BRANCH || spec->kind == SIM_COMPARE_CONSTANT || spec->kind == SIM_COMPARE_FIRST)
		job.result_bits = 32;
	else if (spec->kind == SIM_CONVERT)
		job.result_bits = spec->to_bits;

	/* A function of at most 32 bits fits the registers, so its allocated form runs too. */
	job.allocate = spec->bits < 64 && job.result_bits < 64;
	sim_run_job(&job);
	zc_buf_free(&text);
}

/* The IR names of the operations, in the order of enum sim_op. */
static const char *const sim_names[SO_TRUNC + 1] = {
	"add", "sub", "and", "or", "xor", "mul", "sdiv", "udiv", "srem", "urem",
	"neg", "not", "shl", "lshr", "ashr",
	"icmp", "sext", "zext", "trunc"
};

/* Runs the operations of one width: the arithmetic and logic, the shifts by every constant count, the comparisons in every form. */
static void
sim_run_width(
	unsigned bits)
{
	static const struct sample constants[5] = {
		{ 0x00000000UL, 0x00000000UL }, { 0x00000000UL, 0x00000001UL }, { 0x00000000UL, 0x000000ffUL },
		{ 0x00000001UL, 0x00000000UL }, { 0xffffffffUL, 0xffffffffUL }
	};
	struct sim_spec spec;
	unsigned op;
	unsigned cond;
	unsigned count;
	unsigned number;
	unsigned last_binary;

	/* The two-operand operations; the divisions and the product exist only up to 32 bits, where no helper is called. */
	last_binary = SO_XOR;
	if (bits < 64)
		last_binary = SO_UREM;

	for (op = SO_ADD;
	     op <= last_binary;
	     op++) {
		memset(&spec, 0, sizeof(spec));
		spec.kind = SIM_BINARY;
		spec.op = (enum sim_op)op;
		spec.name = sim_names[op];
		spec.bits = bits;
		sim_run_spec(&spec);
	}

	/* The shifts by a count in a register are for the widths a shift instruction takes. */
	if (bits < 64) {
		for (op = SO_SHL;
		     op <= SO_ASHR;
		     op++) {
			memset(&spec, 0, sizeof(spec));
			spec.kind = SIM_BINARY;
			spec.op = (enum sim_op)op;
			spec.name = sim_names[op];
			spec.bits = bits;
			spec.variable_count = 1;
			sim_run_spec(&spec);
		}
	}

	/* The one-operand operations. */
	for (op = SO_NEG;
	     op <= SO_NOT;
	     op++) {
		memset(&spec, 0, sizeof(spec));
		spec.kind = SIM_UNARY;
		spec.op = (enum sim_op)op;
		spec.name = sim_names[op];
		spec.bits = bits;
		sim_run_spec(&spec);
	}

	/* Every constant count of every shift. */
	for (op = SO_SHL;
	     op <= SO_ASHR;
	     op++) {
		for (count = 0;
		     count < bits;
		     count++) {
			memset(&spec, 0, sizeof(spec));
			spec.kind = SIM_SHIFT;
			spec.op = (enum sim_op)op;
			spec.name = sim_names[op];
			spec.bits = bits;
			spec.count = count;
			sim_run_spec(&spec);
		}
	}

	/* Every condition, as a value, in a branch, and against each constant on either side. */
	for (cond = IR_EQ;
	     cond <= IR_UGE;
	     cond++) {
		memset(&spec, 0, sizeof(spec));
		spec.op = SO_COMPARE;
		spec.name = "icmp";
		spec.bits = bits;
		spec.cond = (enum ir_cond)cond;
		spec.kind = SIM_COMPARE;
		sim_run_spec(&spec);
		spec.kind = SIM_COMPARE_BRANCH;
		sim_run_spec(&spec);
		for (number = 0;
		     number < 5;
		     number++) {
			spec.constant = sample_value(&constants[number]);
			spec.kind = SIM_COMPARE_CONSTANT;
			sim_run_spec(&spec);
			spec.kind = SIM_COMPARE_FIRST;
			sim_run_spec(&spec);
		}
	}
}

/* Runs one conversion between two widths. */
static void
sim_run_conversion(
	enum sim_op op,
	unsigned to_bits,
	unsigned from_bits)
{
	struct sim_spec spec;

	/* The IR text names the result width first and the source width after it. */
	memset(&spec, 0, sizeof(spec));
	spec.kind = SIM_CONVERT;
	spec.op = op;
	spec.name = sim_names[op];
	spec.bits = from_bits;
	spec.to_bits = to_bits;
	sim_run_spec(&spec);
}

/* Checks 64-bit semantics: the register-pair sequences compute what C computes on 64 bits, on edge values and random ones. */
static void
test_pair_semantics(void)
{
	/* Add, subtract, logic, negation, every shift count, and every comparison in every form. */
	sim_run_width(64);

	/* The conversions that reach or leave 64 bits. */
	sim_run_conversion(SO_SEXT, 64, 32);
	sim_run_conversion(SO_ZEXT, 64, 32);
	sim_run_conversion(SO_SEXT, 64, 16);
	sim_run_conversion(SO_ZEXT, 64, 16);
	sim_run_conversion(SO_SEXT, 64, 8);
	sim_run_conversion(SO_ZEXT, 64, 8);
	sim_run_conversion(SO_TRUNC, 32, 64);
	sim_run_conversion(SO_TRUNC, 16, 64);
	sim_run_conversion(SO_TRUNC, 8, 64);
}

/* Checks word semantics: the sequences for 8, 16 and 32 bits compute what C computes, whatever the upper bits of the registers are. */
static void
test_word_semantics(void)
{
	/* Every operation of the three widths. */
	sim_run_width(32);
	sim_run_width(16);
	sim_run_width(8);

	/* The conversions between the narrow widths. */
	sim_run_conversion(SO_SEXT, 32, 16);
	sim_run_conversion(SO_ZEXT, 32, 16);
	sim_run_conversion(SO_SEXT, 32, 8);
	sim_run_conversion(SO_ZEXT, 32, 8);
	sim_run_conversion(SO_TRUNC, 16, 32);
	sim_run_conversion(SO_TRUNC, 8, 32);
	sim_run_conversion(SO_SEXT, 16, 8);
	sim_run_conversion(SO_ZEXT, 16, 8);
	sim_run_conversion(SO_TRUNC, 8, 16);
}

/* What one memory job stores: a value of some bits at an offset of the data the first argument points at. */
struct sim_memory {
	unsigned bits;
	unsigned offset;
	unsigned half;		/* 0: the job stores a value and reads it back; 1: it stores a 64-bit value and reads the high word; 2: the low word; 3: it stores two words and reads a 64-bit value */
};

/* Computes what a memory job returns. */
static int
sim_memory_reference(
	const void *context,
	const uint64_t *arguments,
	uint64_t *result)
{
	const struct sim_memory *memory;

	memory = context;
	if (memory->half == 1) {
		*result = arguments[1] >> 32;
		return 1;
	}

	if (memory->half == 2) {
		*result = arguments[1] & 0xffffffffU;
		return 1;
	}

	if (memory->half == 3) {
		*result = ((arguments[1] & 0xffffffffU) << 32) | (arguments[2] & 0xffffffffU);
		return 1;
	}

	*result = arguments[1] & sim_mask(memory->bits);
	return 1;
}

/* Checks the bytes a memory job left: the value is in big-endian order at its offset, and nothing around it was touched. */
static int
sim_memory_check(
	const struct machine *machine,
	const uint64_t *arguments,
	const struct sim_memory *memory)
{
	uint64_t value;
	unsigned bytes;
	unsigned number;
	unsigned address;

	/* The value that was stored. */
	bytes = memory->bits / 8;
	if (memory->half == 3) {
		bytes = 8;
		value = ((arguments[1] & 0xffffffffU) << 32) | (arguments[2] & 0xffffffffU);
	} else {
		value = arguments[1] & sim_mask(memory->bits);
	}

	/* The bytes before and after it are as the machine began: zero for the data, and not the junk of a register. */
	for (number = 0;
	     number < 32;
	     number++) {
		address = MACHINE_POINTER + number;
		if (number >= memory->offset && number < memory->offset + bytes) {
			if (machine->memory[address] != (unsigned char)(value >> (8 * (bytes - 1 - (number - memory->offset)))))
				return 0;
		} else if (machine->memory[address] != 0) {
			return 0;
		}
	}

	return 1;
}

/* The wrapper that gives a memory job's check the structure it needs. */
static int
sim_memory_check_one(
	const struct machine *machine,
	const uint64_t *arguments);

/* The memory job under test: the check has no context argument, so a job at a time is kept here. */
static const struct sim_memory *sim_memory_current;

/* Checks the memory of the job under test. */
static int
sim_memory_check_one(
	const struct machine *machine,
	const uint64_t *arguments)
{
	return sim_memory_check(machine, arguments, sim_memory_current);
}

/* Runs the memory jobs: a value of each width is stored through a pointer and read back, and its bytes are where a big-endian machine puts them. */
static void
test_memory_semantics(void)
{
	static const unsigned widths[4] = { 8, 16, 32, 64 };
	struct sim_memory memory;
	struct sim_job job;
	struct zc_buf text;
	unsigned number;
	unsigned offset;

	/* Each width, at an even offset (the alignment of every type here is 2). */
	for (number = 0;
	     number < 4;
	     number++) {
		for (offset = 4; offset <= 12; offset += 8) {
			memory.bits = widths[number];
			memory.offset = offset;
			memory.half = 0;
			zc_buf_init(&text);
			zc_buf_printf(&text, "func $f global (i32 v1, i%u v2) -> i%u {\nb0:\n  store.i%u [v1+%u], v2 align 2\n  v3 = load.i%u [v1+%u] align 2\n  ret v3\n}\n",
				      memory.bits, memory.bits, memory.bits, memory.offset, memory.bits, memory.offset);
			zc_buf_putc(&text, 0);
			memset(&job, 0, sizeof(job));
			job.name = "store and load";
			job.text = (const char *)text.data;
			job.argument_count = 2;
			job.argument_bits[0] = 32;
			job.argument_bits[1] = memory.bits;
			job.result_bits = memory.bits;
			job.reference = sim_memory_reference;
			job.context = &memory;
			job.uses_pointer = 1;
			job.allocate = memory.bits < 64;
			sim_memory_current = &memory;
			job.check_memory = sim_memory_check_one;
			sim_run_job(&job);
			zc_buf_free(&text);
		}
	}

	/* A 64-bit value stored whole and read as its two words: the high word is at the lower address. */
	for (number = 1;
	     number <= 2;
	     number++) {
		memory.bits = 64;
		memory.offset = 8;
		memory.half = number;
		zc_buf_init(&text);
		zc_buf_printf(&text, "func $f global (i32 v1, i64 v2) -> i32 {\nb0:\n  store.i64 [v1+8], v2 align 2\n  v3 = load.i32 [v1+%u] align 2\n  ret v3\n}\n", number == 1 ? 8U : 12U);
		zc_buf_putc(&text, 0);
		memset(&job, 0, sizeof(job));
		job.name = "wide store, word load";
		job.text = (const char *)text.data;
		job.argument_count = 2;
		job.argument_bits[0] = 32;
		job.argument_bits[1] = 64;
		job.result_bits = 32;
		job.reference = sim_memory_reference;
		job.context = &memory;
		job.uses_pointer = 1;
		sim_memory_current = &memory;
		job.check_memory = sim_memory_check_one;
		sim_run_job(&job);
		zc_buf_free(&text);
	}

	/* Two words stored and read as a 64-bit value: the first word stored at the lower address is the high word. */
	memory.bits = 64;
	memory.offset = 8;
	memory.half = 3;
	zc_buf_init(&text);
	zc_buf_puts(&text, "func $f global (i32 v1, i32 v2, i32 v3) -> i64 {\nb0:\n  store.i32 [v1+8], v2 align 2\n  store.i32 [v1+12], v3 align 2\n  v4 = load.i64 [v1+8] align 2\n  ret v4\n}\n");
	zc_buf_putc(&text, 0);
	memset(&job, 0, sizeof(job));
	job.name = "word stores, wide load";
	job.text = (const char *)text.data;
	job.argument_count = 3;
	job.argument_bits[0] = 32;
	job.argument_bits[1] = 32;
	job.argument_bits[2] = 32;
	job.result_bits = 64;
	job.reference = sim_memory_reference;
	job.context = &memory;
	job.uses_pointer = 1;
	sim_memory_current = &memory;
	job.check_memory = sim_memory_check_one;
	sim_run_job(&job);
	zc_buf_free(&text);
}

/* The cases of one switch job: the width of the selector, each case value with the result it returns, and the result of the default. */
struct sim_switch {
	unsigned bits;
	unsigned count;
	uint64_t values[8];
	uint32_t results[8];
	uint32_t default_result;
};

/* Computes what a switch job returns. */
static int
sim_switch_reference(
	const void *context,
	const uint64_t *arguments,
	uint64_t *result)
{
	const struct sim_switch *table;
	unsigned number;

	/* The case whose value equals the selector in its width. */
	table = context;
	*result = table->default_result;
	for (number = 0;
	     number < table->count;
	     number++) {
		if ((arguments[0] & sim_mask(table->bits)) == table->values[number])
			*result = table->results[number];
	}

	return 1;
}

/* Runs one switch job on the values given, and on the samples and random ones. */
static void
sim_run_switch(
	const struct sim_switch *table,
	const uint64_t *values,
	unsigned value_count)
{
	struct sim_job job;
	struct zc_buf text;
	unsigned number;

	/* The function: one block for each case, which returns the case's result. */
	zc_buf_init(&text);
	zc_buf_printf(&text, "func $f global (i%u v1) -> i32 {\nb0:\n  switch.i%u v1 [", table->bits, table->bits);
	for (number = 0;
	     number < table->count;
	     number++) {
		if (number != 0)
			zc_buf_puts(&text, ", ");

		zc_buf_printf(&text, "%lu: b%u", (unsigned long)table->values[number], number + 1);
	}

	zc_buf_printf(&text, "] default b%u\n", table->count + 1);
	for (number = 0;
	     number < table->count;
	     number++)
		zc_buf_printf(&text, "b%u:\n  ret %lu\n", number + 1, (unsigned long)table->results[number]);

	zc_buf_printf(&text, "b%u:\n  ret %lu\n}\n", table->count + 1, (unsigned long)table->default_result);
	zc_buf_putc(&text, 0);
	memset(&job, 0, sizeof(job));
	job.name = "switch";
	job.text = (const char *)text.data;
	job.argument_count = 1;
	job.argument_bits[0] = table->bits;
	job.result_bits = 32;
	job.reference = sim_switch_reference;
	job.context = table;
	job.allocate = table->bits < 64;
	job.values0 = values;
	job.value_count0 = value_count;
	sim_run_job(&job);
	zc_buf_free(&text);
}

/* Runs the switch jobs: a dense switch is a jump table, a sparse or narrow one is a chain, a 64-bit one compares the halves. */
static void
test_switch_semantics(void)
{
	static const struct sim_switch dense = {
		32, 5, { 1, 2, 3, 5, 6, 0, 0, 0 }, { 11, 22, 33, 55, 66, 0, 0, 0 }, 99
	};
	static const struct sim_switch dense_high = {
		32, 6, { 0x7ffffffeUL, 0x7fffffffUL, 0x80000000UL, 0x80000001UL, 0x80000002UL, 0x80000004UL, 0, 0 }, { 1, 2, 3, 4, 5, 6, 0, 0 }, 7
	};
	static const struct sim_switch dense_top = {
		32, 4, { 0xfffffffcUL, 0xfffffffdUL, 0xfffffffeUL, 0xffffffffUL, 0, 0, 0, 0 }, { 1, 2, 3, 4, 0, 0, 0, 0 }, 7
	};
	static const struct sim_switch sparse = {
		32, 4, { 1, 100, 1000, 100000, 0, 0, 0, 0 }, { 10, 20, 30, 40, 0, 0, 0, 0 }, 50
	};
	static const struct sim_switch narrow = {
		8, 5, { 0, 1, 2, 3, 255, 0, 0, 0 }, { 5, 6, 7, 8, 9, 0, 0, 0 }, 4
	};
	static const struct sim_switch half = {
		16, 4, { 0, 1, 2, 3, 0, 0, 0, 0 }, { 5, 6, 7, 8, 0, 0, 0, 0 }, 4
	};
	static const struct sim_switch wide = {
		64, 3, { 1, 0x100000002UL, 0xffffffff00000000UL, 0, 0, 0, 0, 0 }, { 1, 2, 3, 0, 0, 0, 0, 0 }, 9
	};
	static const uint64_t probes[] = {
		0, 1, 2, 3, 4, 5, 6, 7, 8, 100, 999, 1000, 1001, 100000, 100001, 255, 256, 0x80, 0xffUL, 0x1ffUL,
		0xfffffffcUL, 0xfffffffdUL, 0xfffffffeUL, 0xffffffffUL, 0x80000000UL, 0x7fffffffUL, 0x7ffffffeUL, 0x80000001UL, 0x80000002UL, 0x80000003UL, 0x80000004UL, 0x80000005UL, 0x100000000UL, 0x100000002UL,
		0x200000002UL, 0xffffffff00000000UL, 0xffffffff00000001UL, 0xffffffffffffffffUL
	};

	sim_run_switch(&dense, probes, (unsigned)(sizeof(probes) / sizeof(probes[0])));
	sim_run_switch(&dense_high, probes, (unsigned)(sizeof(probes) / sizeof(probes[0])));
	sim_run_switch(&dense_top, probes, (unsigned)(sizeof(probes) / sizeof(probes[0])));
	sim_run_switch(&sparse, probes, (unsigned)(sizeof(probes) / sizeof(probes[0])));
	sim_run_switch(&narrow, probes, (unsigned)(sizeof(probes) / sizeof(probes[0])));
	sim_run_switch(&half, probes, (unsigned)(sizeof(probes) / sizeof(probes[0])));
	sim_run_switch(&wide, probes, (unsigned)(sizeof(probes) / sizeof(probes[0])));
}

/* Which function a call job calls and how its result is computed. */
enum sim_call_kind {
	CALL_SUM3,		/* sum3(a, b, c) + a */
	CALL_WIDE,		/* wide(a, b) + a */
	CALL_WORD_SIGNED,	/* word(char a), the argument widened with its sign */
	CALL_WORD_UNSIGNED,	/* word(char a), the argument widened with zero */
	CALL_HALF_SIGNED,	/* word(short a), the argument widened with its sign */
	CALL_RETURN_SIGNED	/* a char result widened with its sign */
};

/* The context of a call job. */
struct sim_call {
	enum sim_call_kind kind;
};

/* Computes what a call job returns. */
static int
sim_call_reference(
	const void *context,
	const uint64_t *arguments,
	uint64_t *result)
{
	const struct sim_call *call;
	uint32_t a;
	uint32_t b;
	uint32_t c;

	call = context;
	a = (uint32_t)arguments[0];
	b = (uint32_t)arguments[1];
	c = (uint32_t)arguments[2];

	/* What the function called computes, and what the caller adds. */
	switch (call->kind) {
	case CALL_SUM3:
		*result = (uint32_t)(a + 2 * b + 3 * c + a);
		break;

	case CALL_WIDE:
		*result = arguments[0] + 5 * (uint64_t)b + arguments[0];
		break;

	case CALL_WORD_SIGNED:
		*result = (uint32_t)((uint32_t)(int32_t)(int8_t)a + 1);
		break;

	case CALL_WORD_UNSIGNED:
		*result = (a & 0xffU) + 1;
		break;

	case CALL_HALF_SIGNED:
		*result = (uint32_t)((uint32_t)(int32_t)(int16_t)a + 1);
		break;

	default:
		*result = (uint32_t)(int32_t)(int8_t)(a + 1);
		break;
	}

	return 1;
}

/* Runs the call jobs: arguments are stored at the stack pointer, a narrow one widened by its C signedness, and results come back in d0 and d1. */
static void
test_call_semantics(void)
{
	static const char *const sum3_text =
		"declare func $sum3\n"
		"func $f global (i32 v1, i32 v2, i32 v3) -> i32 {\nb0:\n  v4 = call.i32 $sum3(i32 v1, i32 v2, i32 v3)\n  v5 = add.i32 v4, v1\n  ret v5\n}\n";
	static const char *const wide_text =
		"declare func $wide\n"
		"func $f global (i64 v1, i32 v2) -> i64 {\nb0:\n  v3 = call.i64 $wide(i64 v1, i32 v2)\n  v4 = add.i64 v3, v1\n  ret v4\n}\n";
	static const char *const byte_text =
		"declare func $word\n"
		"func $f global (i8 v1) -> i32 {\nb0:\n  v2 = call.i32 $word(i8 v1)\n  ret v2\n}\n";
	static const char *const half_text =
		"declare func $word\n"
		"func $f global (i16 v1) -> i32 {\nb0:\n  v2 = call.i32 $word(i16 v1)\n  ret v2\n}\n";
	static const char *const return_text =
		"declare func $word\n"
		"func $f global (i32 v1) -> i8 {\nb0:\n  v2 = call.i32 $word(i32 v1)\n  v3 = trunc.i8.i32 v2\n  ret v3\n}\n";
	static const enum ir_ext sign_extension[1] = { IR_EXT_SIGN };
	static const enum ir_ext zero_extension[1] = { IR_EXT_ZERO };
	static const struct sim_call sum3 = { CALL_SUM3 };
	static const struct sim_call wide = { CALL_WIDE };
	static const struct sim_call byte_signed = { CALL_WORD_SIGNED };
	static const struct sim_call byte_unsigned = { CALL_WORD_UNSIGNED };
	static const struct sim_call half_signed = { CALL_HALF_SIGNED };
	static const struct sim_call return_signed = { CALL_RETURN_SIGNED };
	struct sim_job job;

	/* Three word arguments, a word result, and a use of the first argument after the call. */
	memset(&job, 0, sizeof(job));
	job.name = "call with three words";
	job.text = sum3_text;
	job.argument_count = 3;
	job.argument_bits[0] = 32;
	job.argument_bits[1] = 32;
	job.argument_bits[2] = 32;
	job.result_bits = 32;
	job.reference = sim_call_reference;
	job.context = &sum3;
	job.allocate = 1;
	sim_run_job(&job);

	/* A 64-bit argument and result: the high word comes first and the result is d0 and d1. */
	memset(&job, 0, sizeof(job));
	job.name = "call with a wide value";
	job.text = wide_text;
	job.argument_count = 2;
	job.argument_bits[0] = 64;
	job.argument_bits[1] = 32;
	job.result_bits = 64;
	job.reference = sim_call_reference;
	job.context = &wide;
	sim_run_job(&job);

	/* A narrow argument is widened by the caller as its C type says. */
	memset(&job, 0, sizeof(job));
	job.name = "call with a signed byte";
	job.text = byte_text;
	job.argument_count = 1;
	job.argument_bits[0] = 8;
	job.result_bits = 32;
	job.extensions = sign_extension;
	job.extension_count = 1;
	job.reference = sim_call_reference;
	job.context = &byte_signed;
	job.allocate = 1;
	sim_run_job(&job);

	job.name = "call with an unsigned byte";
	job.extensions = zero_extension;
	job.context = &byte_unsigned;
	sim_run_job(&job);

	job.name = "call with a signed half";
	job.text = half_text;
	job.argument_bits[0] = 16;
	job.extensions = sign_extension;
	job.context = &half_signed;
	sim_run_job(&job);

	/* A narrow result is widened by the callee as its C type says. */
	memset(&job, 0, sizeof(job));
	job.name = "return of a signed byte";
	job.text = return_text;
	job.argument_count = 1;
	job.argument_bits[0] = 32;
	job.result_bits = 32;
	job.result_extension = IR_EXT_SIGN;
	job.reference = sim_call_reference;
	job.context = &return_signed;
	job.allocate = 1;
	sim_run_job(&job);
}

/* Runs the operations that become calls of the runtime before selection: a 64-bit product, division, remainder and shift by a count in a register. */
static void
test_runtime_semantics(void)
{
	struct sim_spec spec;
	unsigned op;

	/* The two-operand operations of 64 bits that are calls. */
	for (op = SO_MUL;
	     op <= SO_UREM;
	     op++) {
		memset(&spec, 0, sizeof(spec));
		spec.kind = SIM_BINARY;
		spec.op = (enum sim_op)op;
		spec.name = sim_names[op];
		spec.bits = 64;
		spec.lower = 1;
		sim_run_spec(&spec);
	}

	/* The shifts by a count in a register. */
	for (op = SO_SHL;
	     op <= SO_ASHR;
	     op++) {
		memset(&spec, 0, sizeof(spec));
		spec.kind = SIM_BINARY;
		spec.op = (enum sim_op)op;
		spec.name = sim_names[op];
		spec.bits = 64;
		spec.variable_count = 1;
		spec.lower = 1;
		sim_run_spec(&spec);
	}
}

/* Prepares the function "f" of the over-aligned tests as lowered (form 0) or as allocated (form 1); returns 0 when that failed. */
static int
aligned_prepare(
	struct fixture *fx,
	const char *const *lines,
	unsigned form)
{
	int status;

	/* Reads and lowers the function. */
	fixture_parse(fx, lines, 0);
	if (!fx->parsed)
		return 0;

	fixture_lower(fx, "f");
	if (!fx->lowered)
		return 0;

	/* The allocated form still names its slots, which is what the machine addresses by slot; the frame layout is tested on its own. */
	if (form == 1) {
		status = cg_allocate(&fx->func, &m68k_cg_target_ops, 0, &fx->diag);
		CHECK_I64(status, 0);
		if (status != 0) {
			show_log(fx->log);
			return 0;
		}

	}

	/* Succeeded: the function is ready to run. */
	return 1;
}

/* Returns an address rounded up to a power of two. */
static uint32_t
aligned_up(
	uint32_t address,
	uint32_t align)
{
	/* The next multiple. */
	return (address + align - 1) & ~(align - 1);
}

/* The distances from a multiple of 4 the machine starts its slots and its stack at: the frame of a caller that keeps only 2 is among them. */
static const uint32_t aligned_biases[] = { 0, 2, 4, 6, 8, 10, 12, 14 };
#define ALIGNED_BIAS_COUNT	8U

/* Checks the text of an over-aligned slot: the slot is made larger and its address is rounded up where it is used; a slot of 4 or less keeps its form. */
static void
test_overaligned_slot_text(void)
{
	static const char *const address_ir[] = {
		"func $f global () -> i32 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const address_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v1.4",
		"1: MOVE v1.4, v0.4",
		"1: ADD $7, v0.4",
		"1: AND $-8, v0.4",
		"1: MOVE v0.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const not_folded_ir[] = {
		"func $f global () -> void {",
		"  slot s0 size 16 align 16 taken",
		"  slot s1 size 4 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  store.i32 [v1+4], 5 align 4",
		"  v2 = slotaddr s1",
		"  store.i32 [v2+0], 6 align 4",
		"  ret",
		"}",
		NULL
	};
	static const char *const not_folded_expected[] = {
		"0: BRA b1",
		"1: LEA [s0+0].4, v2.4",
		"1: MOVE v2.4, v0.4",
		"1: ADD $15, v0.4",
		"1: AND $-16, v0.4",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE $5, [v3+4].4",
		"1: MOVE $6, [s1+0].4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const parameter_ir[] = {
		"agg A0 size 8 align 8",
		"func $f global (blk A0 s0) -> i32 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const parameter_expected[] = {
		"0: LEA [s0+0].4, v3.4",
		"0: MOVE v3.4, v2.4",
		"0: ADD $7, v2.4",
		"0: AND $-8, v2.4",
		"0: MOVEA v2.4, v4.4",
		"0: MOVE [%a6+8].4, [v4+0].4",
		"0: MOVE [%a6+12].4, [v4+4].4",
		"0: BRA b1",
		"1: LEA [s0+0].4, v5.4",
		"1: MOVE v5.4, v0.4",
		"1: ADD $7, v0.4",
		"1: AND $-8, v0.4",
		"1: MOVEA v0.4, v6.4",
		"1: MOVE [v6+4].4, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	struct fixture fx;

	/* An address of an aligned-to-8 slot, rounded by adding 7 and clearing the low 3 bits. */
	expect_function_with("aligned 8 slot address", address_ir, "f", 0, 0, address_expected);

	/* An aligned-to-16 slot is not folded into its access; the aligned-to-4 slot beside it still is. */
	expect_function_with("aligned 16 slot is not folded", not_folded_ir, "f", 0, 0, not_folded_expected);

	/* An aggregate parameter of alignment 8 is copied to the rounded address, and read from the same one. */
	expect_function_with("aligned 8 aggregate parameter", parameter_ir, "f", 0, 0, parameter_expected);

	/* The machine slot of an over-aligned slot is the size plus the alignment less 2, aligned to 4; the others keep their size and alignment. */
	fixture_parse(&fx, not_folded_ir, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK_U64(cg_slot_at(&fx.func, 0)->size, 30);
		CHECK_U64(cg_slot_at(&fx.func, 0)->align, 4);
		CHECK_U64(cg_slot_at(&fx.func, 1)->size, 4);
		CHECK_U64(cg_slot_at(&fx.func, 1)->align, 4);
	}

	fixture_close(&fx);
}

/* Runs the over-aligned slot functions on a machine whose slots start at every distance from a multiple of 4 and checks the addresses they use. */
static void
test_overaligned_slot_run(void)
{
	static const unsigned aligns[2] = { 8, 16 };
	static const unsigned sizes[3] = { 4, 8, 16 };
	static const char *const store_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"  slot s0 size 16 align 16 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  store.i32 [v2+4], v1 align 4",
		"  v3 = slotaddr s0",
		"  v4 = load.i32 [v3+4] align 4",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const long_long_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  store.i64 [v2+0], v1 align 8",
		"  v3 = load.i64 [v2+0] align 8",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const parameter_ir[] = {
		"agg A0 size 8 align 8",
		"func $f global (blk A0 s0) -> i32 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	struct fixture fx;
	struct machine *machine;
	struct zc_buf text;
	uint32_t words[2];
	uint32_t base;
	uint32_t rounded;
	uint32_t slot_size;
	uint64_t result;
	unsigned align_number;
	unsigned size_number;
	unsigned bias_number;
	unsigned form;
	const char *line_array[2];

	machine = malloc(sizeof(*machine));
	CHECK(machine != NULL);
	if (machine == NULL)
		return;

	/* The address of a slot: a multiple of its alignment, not before the slot's start, with the whole object inside the slot's bytes. */
	for (align_number = 0;
	     align_number < 2;
	     align_number++) {
		for (size_number = 0;
		     size_number < 3;
		     size_number++) {
			zc_buf_init(&text);
			zc_buf_printf(&text, "func $f global () -> i32 {\n  slot s0 size %u align %u taken\nb0:\n  v1 = slotaddr s0\n  ret v1\n}\n", sizes[size_number], aligns[align_number]);
			zc_buf_putc(&text, 0);
			line_array[0] = (const char *)text.data;
			line_array[1] = NULL;
			for (form = 0;
			     form < 2;
			     form++) {
				if (!aligned_prepare(&fx, line_array, form)) {
					fixture_close(&fx);
					continue;
				}

				slot_size = (uint32_t)cg_slot_at(&fx.func, 0)->size;
				CHECK_U64(slot_size, sizes[size_number] + aligns[align_number] - 2);
				for (bias_number = 0;
				     bias_number < ALIGNED_BIAS_COUNT;
				     bias_number++) {
					machine_slot_bias = aligned_biases[bias_number];
					machine_stack_bias = 0;
					base = MACHINE_SLOTS + machine_slot_bias;
					result = machine_run(machine, &fx.func, &fx.module, NULL, 0, 0x1234567U + bias_number) >> 32;
					CHECK(!machine->failed);
					CHECK_U64(result % aligns[align_number], 0);
					CHECK(result >= base);
					CHECK(result + sizes[size_number] <= base + slot_size);
				}

				fixture_close(&fx);
			}

			zc_buf_free(&text);
		}
	}

	/* A store and a load through two addresses of an aligned-to-16 slot meet in the same memory, at the rounded address. */
	for (form = 0;
	     form < 2;
	     form++) {
		if (!aligned_prepare(&fx, store_ir, form)) {
			fixture_close(&fx);
			continue;
		}

		for (bias_number = 0;
		     bias_number < ALIGNED_BIAS_COUNT;
		     bias_number++) {
			machine_slot_bias = aligned_biases[bias_number];
			machine_stack_bias = 0;
			words[0] = 0xc0ffee00U + bias_number;
			result = machine_run(machine, &fx.func, &fx.module, words, 1, 0x7654321U + bias_number) >> 32;
			CHECK(!machine->failed);
			CHECK_U64(result, words[0]);
			rounded = aligned_up(MACHINE_SLOTS + machine_slot_bias, 16);
			CHECK_U64(machine_read_memory(machine, rounded + 4, 4), words[0]);
		}

		fixture_close(&fx);
	}

	/* A long long (alignment 8) kept in a local is written and read at one rounded address. */
	for (form = 0;
	     form < 2;
	     form++) {
		if (!aligned_prepare(&fx, long_long_ir, form)) {
			fixture_close(&fx);
			continue;
		}

		for (bias_number = 0;
		     bias_number < ALIGNED_BIAS_COUNT;
		     bias_number++) {
			machine_slot_bias = aligned_biases[bias_number];
			machine_stack_bias = 0;
			words[0] = 0x01234567U;
			words[1] = 0x89abcdefU;
			result = machine_run(machine, &fx.func, &fx.module, words, 2, 0x2468aceU + bias_number);
			CHECK(!machine->failed);
			CHECK_U64(result, ((uint64_t)words[0] << 32) | words[1]);
			rounded = aligned_up(MACHINE_SLOTS + machine_slot_bias, 8);
			CHECK_U64(machine_read_memory(machine, rounded, 4), words[0]);
			CHECK_U64(machine_read_memory(machine, rounded + 4, 4), words[1]);
		}

		fixture_close(&fx);
	}

	/* An aggregate parameter of alignment 8 is copied to the address the body reads. */
	for (form = 0;
	     form < 2;
	     form++) {
		if (!aligned_prepare(&fx, parameter_ir, form)) {
			fixture_close(&fx);
			continue;
		}

		for (bias_number = 0;
		     bias_number < ALIGNED_BIAS_COUNT;
		     bias_number++) {
			machine_slot_bias = aligned_biases[bias_number];
			machine_stack_bias = 0;
			words[0] = 0x0badf00dU;
			words[1] = 0xfeedfaceU + bias_number;
			result = machine_run(machine, &fx.func, &fx.module, words, 2, 0x13579bdU + bias_number) >> 32;
			CHECK(!machine->failed);
			CHECK_U64(result, words[1]);
			rounded = aligned_up(MACHINE_SLOTS + machine_slot_bias, 8);
			CHECK_U64(machine_read_memory(machine, rounded, 4), words[0]);
			CHECK_U64(machine_read_memory(machine, rounded + 4, 4), words[1]);
		}

		fixture_close(&fx);
	}

	machine_slot_bias = 0;
	machine_stack_bias = 0;
	free(machine);
}

/* Checks over-aligned local slots: the text of the lowering, and the addresses they use on a machine whose frame starts anywhere a multiple of 2 does. */
static void
test_overaligned_slot(void)
{
	test_overaligned_slot_text();
	test_overaligned_slot_run();
}

/*
 * Runs the local-exec sequence on the machine, which keeps the thread pointer a bias of 0x7000 above the start of the
 * block of thread-local symbols and puts each symbol 0x20 bytes after the previous one (the symbol's number times
 * 0x20): the address of the sequence is the thread pointer plus the symbol's offset from it, so it must be the symbol's
 * place in the block whatever the offset into the symbol, in a function that makes two such addresses and an ordinary
 * call between the uses (which destroys d0, d1, a0 and a1, where nothing may be kept).
 */
static void
test_tls_offset(void)
{
	static const char *const tls_ir[] = {
		"object $t size 16 align 4 global tls zero",
		"object $u size 8 align 4 global tls zero",
		"declare func $word",
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = globaladdr $t+4",
		"  v3 = globaladdr $u+0",
		"  store.i32 [v2+0], v1 align 4",
		"  v4 = call.i32 $word(i32 v1)",
		"  store.i32 [v3+0], v4 align 4",
		"  v5 = load.i32 [$t+2+2] align 4",
		"  v6 = load.i32 [$u+0] align 4",
		"  v7 = add.i32 v5, v6",
		"  ret v7",
		"}",
		NULL
	};
	struct fixture fx;
	struct machine *machine;
	uint32_t t_place;
	uint32_t u_place;
	uint32_t value;
	uint64_t result;
	unsigned form;

	machine = malloc(sizeof(*machine));
	CHECK(machine != NULL);
	if (machine == NULL)
		return;

	/* Both the lowered function and the allocated one. */
	for (form = 0;
	     form < 2;
	     form++) {
		if (!aligned_prepare(&fx, tls_ir, form)) {
			fixture_close(&fx);
			continue;
		}

		value = 0x12345678U;
		result = machine_run(machine, &fx.func, &fx.module, &value, 1, 0x7654321U) >> 32;
		CHECK(!machine->failed);

		/* The places: the block's start plus 0x20 times the symbol's number, plus the offset into the symbol. */
		t_place = MACHINE_TLS_BLOCK + MACHINE_TLS_SYMBOL_SIZE * ir_symbol_find(&fx.module, "t") + 4U;
		u_place = MACHINE_TLS_BLOCK + MACHINE_TLS_SYMBOL_SIZE * ir_symbol_find(&fx.module, "u");

		/* The first store is the argument, the second the result of word, which is one more; the sum of both is the result. */
		CHECK_U64(machine_read_memory(machine, t_place, 4), 0x12345678U);
		CHECK_U64(machine_read_memory(machine, u_place, 4), 0x12345679U);
		CHECK_U64(result, 0x12345678U + 0x12345679U);
		fixture_close(&fx);
	}

	free(machine);
}

/* Checks alloca aligned to 8 and 16: the text, the refusal beyond 16, and the block on a machine whose stack pointer is only a multiple of 2. */
static void
test_alloca_aligned(void)
{
	static const char *const alloca_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = alloca v1 align 8",
		"  v3 = alloca 40 align 16",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const alloca_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVE v0.4, v3.4",
		"1: ADD $9, v3.4",
		"1: AND $-4, v3.4",
		"1: SUB v3.4, %a7.4",
		"1: ALLOCA_ADDR v1.4",
		"1: ADD $7, v1.4",
		"1: AND $-8, v1.4",
		"1: MOVEQ $40, v4.4",
		"1: ADD $17, v4.4",
		"1: AND $-4, v4.4",
		"1: SUB v4.4, %a7.4",
		"1: ALLOCA_ADDR v2.4",
		"1: ADD $15, v2.4",
		"1: AND $-16, v2.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const too_aligned_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = alloca v1 align 32",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const two_blocks_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = alloca 8 align 8",
		"  store.i32 [v1+0], 11 align 4",
		"  store.i32 [v1+4], 12 align 4",
		"  v2 = alloca 8 align 16",
		"  store.i32 [v2+0], 21 align 4",
		"  store.i32 [v2+4], 22 align 4",
		"  v3 = load.i32 [v1+4] align 4",
		"  ret v3",
		"}",
		NULL
	};
	static const unsigned aligns[2] = { 8, 16 };
	static const unsigned sizes[6] = { 1, 4, 5, 8, 17, 40 };
	struct fixture fx;
	struct machine *machine;
	struct zc_buf text;
	const char *line_array[2];
	uint32_t words[1];
	uint32_t stack_before;
	uint32_t stack_after;
	uint32_t address;
	uint64_t result;
	unsigned align_number;
	unsigned size_number;
	unsigned bias_number;
	unsigned form;

	/* The sequence for an alloca aligned to 8 and one aligned to 16: the size gains the alignment less 2 and the address is rounded up. */
	expect_function_with("aligned alloca", alloca_ir, "f", 0, 0, alloca_expected);

	/* A larger alignment is still refused. */
	expect_refusal("alloca alignment", too_aligned_ir, "f", 0, "aligned to more than 16 bytes");

	machine = malloc(sizeof(*machine));
	CHECK(machine != NULL);
	if (machine == NULL)
		return;

	/* The block is aligned, lies between the new and the old stack pointer, and the stack pointer keeps its distance from a multiple of 4. */
	for (align_number = 0;
	     align_number < 2;
	     align_number++) {
		for (size_number = 0;
		     size_number < 6;
		     size_number++) {
			zc_buf_init(&text);
			zc_buf_printf(&text, "func $f global (i32 v1) -> i32 {\nb0:\n  v2 = alloca v1 align %u\n  ret v2\n}\n", aligns[align_number]);
			zc_buf_putc(&text, 0);
			line_array[0] = (const char *)text.data;
			line_array[1] = NULL;
			for (form = 0;
			     form < 2;
			     form++) {
				if (!aligned_prepare(&fx, line_array, form)) {
					fixture_close(&fx);
					continue;
				}

				for (bias_number = 0;
				     bias_number < ALIGNED_BIAS_COUNT;
				     bias_number++) {
					machine_slot_bias = 0;
					machine_stack_bias = aligned_biases[bias_number];
					words[0] = sizes[size_number];
					stack_before = MACHINE_STACK + machine_stack_bias;
					address = (uint32_t)(machine_run(machine, &fx.func, &fx.module, words, 1, 0x55aa55U + bias_number) >> 32);
					stack_after = machine->reg[M68K_A7];
					CHECK(!machine->failed);
					CHECK_U64(address % aligns[align_number], 0);
					CHECK(address >= stack_after);
					CHECK(address + sizes[size_number] <= stack_before);
					CHECK_U64(stack_after % 4, stack_before % 4);
				}

				fixture_close(&fx);
			}

			zc_buf_free(&text);
		}
	}

	/* Two blocks of different alignments do not overlap: the first keeps what was stored in it. */
	for (form = 0;
	     form < 2;
	     form++) {
		if (!aligned_prepare(&fx, two_blocks_ir, form)) {
			fixture_close(&fx);
			continue;
		}

		for (bias_number = 0;
		     bias_number < ALIGNED_BIAS_COUNT;
		     bias_number++) {
			machine_slot_bias = 0;
			machine_stack_bias = aligned_biases[bias_number];
			result = machine_run(machine, &fx.func, &fx.module, NULL, 0, 0x77bb77U + bias_number) >> 32;
			CHECK(!machine->failed);
			CHECK_U64(result, 12);
		}

		fixture_close(&fx);
	}

	machine_stack_bias = 0;
	free(machine);
}

/*
 * The tests of the atomic operations and the fence.
 *
 * The expected machine code is written from the rules of the selection: a load and a store are the plain move of their width
 * whatever the memory order, a fence is nothing, a read-modify-write is a loop of compare and swap in blocks of its own (the
 * old value is read before the loop, the loop copies it, applies the operation to the copy and swaps, and goes round while the
 * swap leaves the Z flag clear), and a compare-and-exchange is one swap and two blocks that set the result and write the value
 * found back.  The old value of a loop is in the register the swap compares, so a failed swap leaves the value found there.
 */

/* Lowers a function that is a signature, one instruction and a return, and compares it with the expected machine code. */
static void
expect_atomic_function(
	const char *name,
	const char *signature,
	const char *body,
	const char *tail,
	const char *const *expected)
{
	const char *lines[6];

	/* The function is the signature, the entry block, the instruction, the return and the end. */
	lines[0] = signature;
	lines[1] = "b0:";
	lines[2] = body;
	lines[3] = tail;
	lines[4] = "}";
	lines[5] = NULL;
	expect_function_with(name, lines, "f", 0, 0, expected);
}

/* Checks atomic load store: every memory order and width is the plain move, and a constant is stored as it is. */
static void
test_atomic_load_store(void)
{
	static const char *const memory_ir[] = {
		"func $f global (i32 v1, i8 v2, i16 v3, i32 v4) -> i32 {",
		"b0:",
		"  v5 = atomic.load.i8 [v1] relaxed",
		"  v6 = atomic.load.i16 [v1] acquire",
		"  v7 = atomic.load.i32 [v1] seq_cst",
		"  atomic.store.i8 [v1], v2 release",
		"  atomic.store.i16 [v1], v3 seq_cst",
		"  atomic.store.i32 [v1], v4 relaxed",
		"  atomic.store.i32 [v1], 5 seq_cst",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const memory_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+15].1, v1.1",
		"0: MOVE [%a6+18].2, v2.2",
		"0: MOVE [%a6+20].4, v3.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v7.4",
		"1: MOVE [v7+0].1, v4.1",
		"1: MOVEA v0.4, v8.4",
		"1: MOVE [v8+0].2, v5.2",
		"1: MOVEA v0.4, v9.4",
		"1: MOVE [v9+0].4, v6.4",
		"1: MOVEA v0.4, v10.4",
		"1: MOVE v1.1, [v10+0].1",
		"1: MOVEA v0.4, v11.4",
		"1: MOVE v2.2, [v11+0].2",
		"1: MOVEA v0.4, v12.4",
		"1: MOVE v3.4, [v12+0].4",
		"1: MOVEA v0.4, v13.4",
		"1: MOVE $5, [v13+0].4",
		"1: MOVE v6.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};
	static const char *const global_ir[] = {
		"object $g size 4 align 4 global zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = atomic.load.i32 [$g+0] seq_cst",
		"  atomic.store.i32 [$g+0], v1 seq_cst",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const global_expected[] = {
		"0: BRA b1",
		"1: MOVE [$g+0 pcrel].4, v0.4",
		"1: MOVE v0.4, [$g+0 pcrel].4",
		"1: MOVE v0.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("atomic loads and stores", memory_ir, "f", 0, 0, memory_expected);
	expect_function_with("atomic access of a symbol", global_ir, "f", 0, 0, global_expected);
}

/* Checks atomic rmw: the six operations at the three widths, in a loop that copies the old value, applies the operation and swaps. */
static void
test_atomic_rmw(void)
{
	static const char *const add_word[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE [v3+0].4, v4.4",
		"1: BRA b2",
		"2: MOVE v4.4, v5.4",
		"2: ADD v1.4, v5.4",
		"2: CAS v4.4, v5.4, [v3+0].4",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v4.4, v2.4",
		"3: MOVE v2.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const sub_word[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE [v3+0].4, v4.4",
		"1: BRA b2",
		"2: MOVE v4.4, v5.4",
		"2: SUB v1.4, v5.4",
		"2: CAS v4.4, v5.4, [v3+0].4",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v4.4, v2.4",
		"3: MOVE v2.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const and_word[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE [v3+0].4, v4.4",
		"1: BRA b2",
		"2: MOVE v4.4, v5.4",
		"2: AND v1.4, v5.4",
		"2: CAS v4.4, v5.4, [v3+0].4",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v4.4, v2.4",
		"3: MOVE v2.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const or_word[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE [v3+0].4, v4.4",
		"1: BRA b2",
		"2: MOVE v4.4, v5.4",
		"2: OR v1.4, v5.4",
		"2: CAS v4.4, v5.4, [v3+0].4",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v4.4, v2.4",
		"3: MOVE v2.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const xor_word[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE [v3+0].4, v4.4",
		"1: BRA b2",
		"2: MOVE v4.4, v5.4",
		"2: EOR v1.4, v5.4",
		"2: CAS v4.4, v5.4, [v3+0].4",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v4.4, v2.4",
		"3: MOVE v2.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const xchg_word[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE [v3+0].4, v4.4",
		"1: BRA b2",
		"2: MOVE v1.4, v5.4",
		"2: CAS v4.4, v5.4, [v3+0].4",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v4.4, v2.4",
		"3: MOVE v2.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const add_half[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+14].2, v1.2",
		"0: BRA b1",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE [v3+0].2, v4.2",
		"1: BRA b2",
		"2: MOVE v4.2, v5.2",
		"2: ADD v1.2, v5.2",
		"2: CAS v4.2, v5.2, [v3+0].2",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v4.4, v2.4",
		"3: MOVE v2.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const xor_byte[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+15].1, v1.1",
		"0: BRA b1",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE [v3+0].1, v4.1",
		"1: BRA b2",
		"2: MOVE v4.1, v5.1",
		"2: EOR v1.1, v5.1",
		"2: CAS v4.1, v5.1, [v3+0].1",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v4.4, v2.4",
		"3: MOVE v2.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const xchg_byte[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+15].1, v1.1",
		"0: BRA b1",
		"1: MOVEA v0.4, v3.4",
		"1: MOVE [v3+0].1, v4.1",
		"1: BRA b2",
		"2: MOVE v1.1, v5.1",
		"2: CAS v4.1, v5.1, [v3+0].1",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v4.4, v2.4",
		"3: MOVE v2.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const add_constant[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v2.4",
		"1: MOVEQ $3, v3.4",
		"1: MOVE [v2+0].4, v4.4",
		"1: BRA b2",
		"2: MOVE v4.4, v5.4",
		"2: ADD v3.4, v5.4",
		"2: CAS v4.4, v5.4, [v2+0].4",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v4.4, v1.4",
		"3: MOVE v1.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const global_xchg[] = {
		"0: BRA b1",
		"1: LEA [$g+0 pcrel].4, v1.4",
		"1: MOVEQ $9, v2.4",
		"1: MOVE [v1+0].4, v3.4",
		"1: BRA b2",
		"2: MOVE v2.4, v4.4",
		"2: CAS v3.4, v4.4, [v1+0].4",
		"2: BCC NE, b2",
		"2: BRA b3",
		"3: MOVE v3.4, v0.4",
		"3: MOVE v0.4, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	static const char *const global_ir[] = {
		"object $g size 4 align 4 global zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = atomic.rmw.xchg.i32 [$g+0], 9 acq_rel",
		"  ret v1",
		"}",
		NULL
	};

	expect_atomic_function("rmw add word", "func $f global (i32 v1, i32 v2) -> i32 {", "  v3 = atomic.rmw.add.i32 [v1], v2 seq_cst", "  ret v3", add_word);
	expect_atomic_function("rmw sub word", "func $f global (i32 v1, i32 v2) -> i32 {", "  v3 = atomic.rmw.sub.i32 [v1], v2 acq_rel", "  ret v3", sub_word);
	expect_atomic_function("rmw and word", "func $f global (i32 v1, i32 v2) -> i32 {", "  v3 = atomic.rmw.and.i32 [v1], v2 relaxed", "  ret v3", and_word);
	expect_atomic_function("rmw or word", "func $f global (i32 v1, i32 v2) -> i32 {", "  v3 = atomic.rmw.or.i32 [v1], v2 release", "  ret v3", or_word);
	expect_atomic_function("rmw xor word", "func $f global (i32 v1, i32 v2) -> i32 {", "  v3 = atomic.rmw.xor.i32 [v1], v2 acquire", "  ret v3", xor_word);
	expect_atomic_function("rmw xchg word", "func $f global (i32 v1, i32 v2) -> i32 {", "  v3 = atomic.rmw.xchg.i32 [v1], v2 seq_cst", "  ret v3", xchg_word);
	expect_atomic_function("rmw add half", "func $f global (i32 v1, i16 v2) -> i16 {", "  v3 = atomic.rmw.add.i16 [v1], v2 seq_cst", "  ret v3", add_half);
	expect_atomic_function("rmw xor byte", "func $f global (i32 v1, i8 v2) -> i8 {", "  v3 = atomic.rmw.xor.i8 [v1], v2 seq_cst", "  ret v3", xor_byte);
	expect_atomic_function("rmw xchg byte", "func $f global (i32 v1, i8 v2) -> i8 {", "  v3 = atomic.rmw.xchg.i8 [v1], v2 seq_cst", "  ret v3", xchg_byte);
	expect_atomic_function("rmw add constant", "func $f global (i32 v1) -> i32 {", "  v2 = atomic.rmw.add.i32 [v1], 3 seq_cst", "  ret v2", add_constant);
	expect_function_with("rmw exchange of a symbol", global_ir, "f", 0, 0, global_xchg);
}

/* Checks cmpxchg: one swap, then a block that writes the value found back and sets 0 and a block that sets 1. */
static void
test_cmpxchg(void)
{
	static const char *const word_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: MOVE [%a6+16].4, v2.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v4.4",
		"1: MOVEA v1.4, v5.4",
		"1: MOVE [v5+0].4, v6.4",
		"1: CAS v6.4, v2.4, [v4+0].4",
		"1: BCC EQ, b3",
		"1: BRA b2",
		"2: MOVE v6.4, [v5+0].4",
		"2: MOVEQ $0, v3.4",
		"2: BRA b4",
		"3: MOVEQ $1, v3.4",
		"3: BRA b4",
		"4: MOVE v3.4, %d0.4",
		"4: RTS mask=1",
		NULL
	};
	static const char *const byte_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: MOVE [%a6+19].1, v2.1",
		"0: BRA b1",
		"1: MOVEA v0.4, v4.4",
		"1: MOVEA v1.4, v5.4",
		"1: MOVE [v5+0].1, v6.1",
		"1: CAS v6.1, v2.1, [v4+0].1",
		"1: BCC EQ, b3",
		"1: BRA b2",
		"2: MOVE v6.1, [v5+0].1",
		"2: MOVEQ $0, v3.4",
		"2: BRA b4",
		"3: MOVEQ $1, v3.4",
		"3: BRA b4",
		"4: MOVE v3.4, %d0.4",
		"4: RTS mask=1",
		NULL
	};
	static const char *const half_constant_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+12].4, v1.4",
		"0: BRA b1",
		"1: MOVEA v0.4, v3.4",
		"1: MOVEA v1.4, v4.4",
		"1: MOVE $300, v5.4",
		"1: MOVE [v4+0].2, v6.2",
		"1: CAS v6.2, v5.2, [v3+0].2",
		"1: BCC EQ, b3",
		"1: BRA b2",
		"2: MOVE v6.2, [v4+0].2",
		"2: MOVEQ $0, v2.4",
		"2: BRA b4",
		"3: MOVEQ $1, v2.4",
		"3: BRA b4",
		"4: MOVE v2.4, %d0.4",
		"4: RTS mask=1",
		NULL
	};

	expect_atomic_function("cmpxchg word", "func $f global (i32 v1, i32 v2, i32 v3) -> i32 {", "  v4 = cmpxchg.i32 [v1], [v2], v3 seq_cst seq_cst", "  ret v4", word_expected);
	expect_atomic_function("cmpxchg byte", "func $f global (i32 v1, i32 v2, i8 v3) -> i32 {", "  v4 = cmpxchg.i8 [v1], [v2], v3 acq_rel acquire", "  ret v4", byte_expected);
	expect_atomic_function("cmpxchg half, constant desired", "func $f global (i32 v1, i32 v2) -> i32 {", "  v3 = cmpxchg.i16 [v1], [v2], 300 relaxed relaxed", "  ret v3", half_constant_expected);
}

/* Checks fence empty: every memory order of a fence, and a signal fence, makes no instruction. */
static void
test_fence_empty(void)
{
	static const char *const fences_ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  fence relaxed",
		"  fence consume",
		"  fence acquire",
		"  fence release",
		"  fence acq_rel",
		"  fence seq_cst",
		"  fence.signal seq_cst",
		"  fence.signal acquire",
		"  ret",
		"}",
		NULL
	};
	static const char *const fences_expected[] = {
		"0: BRA b1",
		"1: RTS mask=0",
		NULL
	};

	expect_function_with("fences", fences_ir, "f", 0, 0, fences_expected);
}

/* Runs the lowering of a function in a child process and tells whether it aborted with an internal error. */
static int
atomic_lowering_aborts(
	const char *const *lines)
{
	struct fixture fx;
	int wait_status;
	pid_t child;
	pid_t waited;

	/* Flushes the output so that the child does not repeat it. */
	fflush(stdout);
	child = fork();
	if (child == 0) {
		check_child_no_core();
		freopen("/dev/null", "w", stderr);
		fixture_parse(&fx, lines, 0);
		fixture_lower(&fx, "f");
		_exit(0);
	}

	/* Waits for the child and looks at how it ended. */
	waited = waitpid(child, &wait_status, 0);
	CHECK(waited == child);
	if (WIFSIGNALED(wait_status) && WTERMSIG(wait_status) == SIGABRT)
		return 1;

	return 0;
}

/* Checks atomic wide: an access wider than a word is a call made before selection, and selection itself stops on one. */
static void
test_atomic_wide(void)
{
	static const char *const wide_ir[] = {
		"func $f global (i32 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.add.i64 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const wide_load_ir[] = {
		"func $f global (i32 v1) -> i64 {",
		"b0:",
		"  v2 = atomic.load.i64 [v1] relaxed",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const wide_store_ir[] = {
		"func $f global (i32 v1, i64 v2) -> void {",
		"b0:",
		"  atomic.store.i64 [v1], v2 release",
		"  ret",
		"}",
		NULL
	};
	static const char *const wide_cmpxchg_ir[] = {
		"func $f global (i32 v1, i32 v2, i64 v3) -> i32 {",
		"b0:",
		"  v4 = cmpxchg.i64 [v1], [v2], v3 seq_cst seq_cst",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const load_expected[] = {
		"0: MOVE [%a6+8].4, v2.4",
		"0: BRA b1",
		"1: MOVE v2.4, [%a7+0].4",
		"1: MOVE $0, [%a7+4].4",
		"1: JSR $__atomic_load_8+0 call, {stack=8}, {hidden=0}",
		"1: MOVE %d0.4, v1.4",
		"1: MOVE %d1.4, v0.4",
		"1: MOVE v1.4, %d0.4",
		"1: MOVE v0.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};
	struct fixture fx;
	struct zc_buf actual;
	int status;

	/* A load, as the runtime function the IR lowering names, with the address and the order as its two arguments. */
	expect_function_with("wide load is a call", wide_load_ir, "f", 0, 1, load_expected);

	/* The other three are calls too, and no compare and swap is made for any of them. */
	fixture_parse(&fx, wide_ir, 0);
	if (fx.parsed) {
		status = ir_lower_run(&fx.module);
		CHECK_I64(status, 0);
		fixture_lower(&fx, "f");
	}

	if (fx.lowered) {
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.func);
		CHECK(strstr((const char *)actual.data, "$__atomic_fetch_add_8+0 call") != NULL);
		CHECK(strstr((const char *)actual.data, "CAS") == NULL);
		zc_buf_free(&actual);
	}

	fixture_close(&fx);
	fixture_parse(&fx, wide_store_ir, 0);
	if (fx.parsed) {
		status = ir_lower_run(&fx.module);
		CHECK_I64(status, 0);
		fixture_lower(&fx, "f");
	}

	if (fx.lowered) {
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.func);
		CHECK(strstr((const char *)actual.data, "$__atomic_store_8+0 call") != NULL);
		CHECK(strstr((const char *)actual.data, "CAS") == NULL);
		zc_buf_free(&actual);
	}

	fixture_close(&fx);
	fixture_parse(&fx, wide_cmpxchg_ir, 0);
	if (fx.parsed) {
		status = ir_lower_run(&fx.module);
		CHECK_I64(status, 0);
		fixture_lower(&fx, "f");
	}

	if (fx.lowered) {
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.func);
		CHECK(strstr((const char *)actual.data, "$__atomic_compare_exchange_8+0 call") != NULL);
		CHECK(strstr((const char *)actual.data, "CAS") == NULL);
		zc_buf_free(&actual);
	}

	fixture_close(&fx);

	/* Selection that is given such an access without the call being made is a mistake of the caller. */
	CHECK_I64(atomic_lowering_aborts(wide_load_ir), 1);
	CHECK_I64(atomic_lowering_aborts(wide_store_ir), 1);
	CHECK_I64(atomic_lowering_aborts(wide_ir), 1);
	CHECK_I64(atomic_lowering_aborts(wide_cmpxchg_ir), 1);
}

/* Checks cas operand info: the compare register is read and written, the update register is read and the memory names only its base. */
static void
test_cas_operand_info(void)
{
	struct cg_operand_info info;
	struct cg_inst inst;

	memset(&inst, 0, sizeof(inst));
	inst.opcode = M68K_CAS;
	inst.operand_count = 3;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 4);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE + 1, 4);
	inst.op[2] = cg_opd_mem(CG_VREG_BASE + 2, CG_REG_NONE, 1, 0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], CG_USE | CG_DEF);
	CHECK_U64(info.flags[1], CG_USE);
	CHECK_U64(info.flags[2], 0);
	CHECK_U64(info.is_terminator, 0);
	CHECK_U64(info.is_call, 0);
	CHECK_U64(info.is_copy, 0);
	CHECK_U64(list_length(info.clobbers), 0);
	CHECK_U64(list_length(info.implicit_defs), 0);
	CHECK_U64(list_length(info.implicit_uses), 0);
}

/*
 * The semantic tests of the atomic operations.
 *
 * The lowered function runs on the machine, whose compare and swap follows the instruction set manual (the flags of the memory
 * minus Dc; equal memory takes Du, any other memory goes to Dc).  A pattern of bytes is put around the object before the run, so
 * a write that is too wide or at the wrong place changes a byte the test looks at.
 *
 * Values referenced: [M68KPRM] CAS (the condition codes are set as CMP sets them; on a match Du is written to the destination,
 * otherwise the destination is written to Dc).
 */

/* The bytes of the area the atomic tests work on, where in it the object and the place of the expected value are. */
#define ATOMIC_AREA		32U
#define ATOMIC_PLACE_OFFSET	24U

/* The names of the operations of a read-modify-write, in the order of enum ir_rmw_op. */
static const char *const atomic_rmw_names[6] = { "xchg", "add", "sub", "and", "or", "xor" };

/* Fills the area with a pattern no operand of the tests equals. */
static void
atomic_pattern(
	unsigned char *area)
{
	unsigned number;

	/* A different byte at every place. */
	for (number = 0;
	     number < ATOMIC_AREA;
	     number++)
		area[number] = (unsigned char)(0xa5U + 37U * number);
}

/* Writes a value of size bytes at an offset of the area, the most significant byte first. */
static void
atomic_put(
	unsigned char *area,
	unsigned offset,
	unsigned size,
	uint32_t value)
{
	unsigned number;

	/* The big endian image of the value. */
	for (number = 0;
	     number < size;
	     number++)
		area[offset + number] = (unsigned char)(value >> (8 * (size - 1 - number)));
}

/* Returns the offset of the object of a size in the area: a byte at an odd place, a half at 2 mod 4, a word at a multiple of 4. */
static unsigned
atomic_offset(
	unsigned size)
{
	/* The places differ so that a wider access than the size reaches neighbours that differ. */
	if (size == 1)
		return 5;

	if (size == 2)
		return 6;

	return 4;
}

/* Returns what a read-modify-write of the IR operation makes of an old value and an operand, cut to the width. */
static uint32_t
atomic_rmw_reference(
	unsigned operation,
	uint32_t old,
	uint32_t operand,
	unsigned size)
{
	uint32_t result;

	/* The operation as C computes it; the width is cut afterwards. */
	switch (operation) {
	case IR_RMW_XCHG:
		result = operand;
		break;

	case IR_RMW_ADD:
		result = old + operand;
		break;

	case IR_RMW_SUB:
		result = old - operand;
		break;

	case IR_RMW_AND:
		result = old & operand;
		break;

	case IR_RMW_OR:
		result = old | operand;
		break;

	default:
		result = old ^ operand;
		break;
	}

	return result & machine_mask(size);
}

/*
 * Prepares function "f" of the atomic tests in the lowered form (0) or the allocated form (1); returns 0 when that failed.
 *
 * The allocated form is checked as allocated code is, unless the function has frame slots, which the machine addresses by slot and
 * which the check wants resolved by the frame layout (tested on its own).
 */
static int
atomic_prepare(
	struct fixture *fx,
	const char *text,
	unsigned form,
	int verify)
{
	const char *lines[2];
	int status;

	/* Reads and lowers the function. */
	lines[0] = text;
	lines[1] = NULL;
	fixture_parse(fx, lines, 0);
	if (!fx->parsed)
		return 0;

	fixture_lower(fx, "f");
	if (!fx->lowered)
		return 0;

	/* The allocated form must pass the checks of the allocated code too. */
	if (form == 1) {
		status = cg_allocate(&fx->func, &m68k_cg_target_ops, 0, &fx->diag);
		CHECK_I64(status, 0);
		if (status != 0) {
			show_log(fx->log);
			return 0;
		}

		if (verify) {
			status = cg_verify(&fx->func, &m68k_cg_target_ops, 1, &fx->diag);
			CHECK_I64(status, 0);
			if (status != 0) {
				show_log(fx->log);
				return 0;
			}
		}
	}

	/* Succeeded: ready to run. */
	return 1;
}

/* Runs a function on the machine with the area as it is given; returns the result registers and leaves the area after the run in the machine. */
static uint64_t
atomic_run(
	struct machine *machine,
	const struct fixture *fx,
	const unsigned char *area,
	const uint32_t *words,
	unsigned word_count,
	uint64_t seed)
{
	uint64_t result;

	/* The area is copied in after the machine is reset. */
	machine_preload = area;
	machine_preload_size = ATOMIC_AREA;
	result = machine_run(machine, &fx->func, &fx->module, words, word_count, seed);
	machine_preload = NULL;
	machine_preload_size = 0;
	semantic_runs++;
	return result;
}

/* Runs each operation of a read-modify-write at each width, with the operand in a register and as a constant, on many values. */
static void
test_atomic_rmw_semantics(void)
{
	static const uint32_t constants[3] = { 0x35U, 0x1234U, 0x7ab3c5d1U };
	struct fixture fx;
	struct machine *machine;
	struct zc_buf text;
	unsigned char area[ATOMIC_AREA];
	unsigned char want[ATOMIC_AREA];
	uint32_t words[2];
	uint32_t mask;
	uint32_t old;
	uint32_t operand;
	uint32_t result;
	uint64_t seed;
	unsigned operation;
	unsigned width;
	unsigned size;
	unsigned offset;
	unsigned constant;
	unsigned form;
	unsigned first;
	unsigned second;
	unsigned total;
	unsigned long failures_before;

	machine = malloc(sizeof(*machine));
	CHECK(machine != NULL);
	if (machine == NULL)
		return;

	total = (unsigned)(sizeof(sample_values) / sizeof(sample_values[0]));
	seed = 0x5a5a1234U;
	for (operation = 0;
	     operation < 6;
	     operation++) {
		for (width = 0;
		     width < 3;
		     width++) {
			size = 1U << width;
			mask = machine_mask(size);
			offset = atomic_offset(size);
			for (constant = 0;
			     constant < 2;
			     constant++) {
				/* The operand is the second parameter, or the constant the text names. */
				zc_buf_init(&text);
				if (constant)
					zc_buf_printf(&text, "func $f global (i32 v1) -> i%u {\nb0:\n  v2 = atomic.rmw.%s.i%u [v1], %lu seq_cst\n  ret v2\n}\n",
						      size * 8, atomic_rmw_names[operation], size * 8, (unsigned long)(constants[width] & mask));
				else
					zc_buf_printf(&text, "func $f global (i32 v1, i%u v2) -> i%u {\nb0:\n  v3 = atomic.rmw.%s.i%u [v1], v2 seq_cst\n  ret v3\n}\n",
						      size * 8, size * 8, atomic_rmw_names[operation], size * 8);

				zc_buf_putc(&text, 0);
				for (form = 0;
				     form < 2;
				     form++) {
					if (!atomic_prepare(&fx, (const char *)text.data, form, 1)) {
						fixture_close(&fx);
						continue;
					}

					semantic_functions++;
					failures_before = check_failures;
					for (first = 0;
					     first < total && check_failures == failures_before;
					     first++) {
						for (second = 0;
						     second < total && check_failures == failures_before;
						     second++) {
							old = sample_values[first].low & mask;
							operand = sample_values[second].low & mask;
							if (constant)
								operand = constants[width] & mask;

							atomic_pattern(area);
							atomic_put(area, offset, size, old);
							memcpy(want, area, sizeof(want));
							atomic_put(want, offset, size, atomic_rmw_reference(operation, old, operand, size));
							words[0] = MACHINE_POINTER + offset;
							words[1] = operand | (0xdeadbeefU & ~mask);
							sim_random(&seed);
							result = (uint32_t)(atomic_run(machine, &fx, area, words, constant ? 1 : 2, seed) >> 32) & mask;
							if (machine->failed || result != old || memcmp(machine->memory + MACHINE_POINTER, want, ATOMIC_AREA) != 0) {
								printf("  atomic rmw %s, %u bytes, %s, %s: old %08lx operand %08lx: result %08lx, the machine %s\n", atomic_rmw_names[operation], size,
								       constant ? "constant" : "register", form ? "allocated" : "lowered", (unsigned long)old, (unsigned long)operand,
								       (unsigned long)result, machine->failed ? "failed" : "ran");
								CHECK(0);
							}

							/* A constant operand does not change with the second index. */
							if (constant)
								break;
						}
					}

					fixture_close(&fx);
				}

				zc_buf_free(&text);
			}
		}
	}

	free(machine);
}

/* Runs the compare-and-exchange at each width on pairs of values where the expected value is the object's and where it is not. */
static void
test_cmpxchg_semantics(void)
{
	struct fixture fx;
	struct machine *machine;
	struct zc_buf text;
	unsigned char area[ATOMIC_AREA];
	unsigned char want[ATOMIC_AREA];
	uint32_t words[3];
	uint32_t mask;
	uint32_t object;
	uint32_t expected;
	uint32_t desired;
	uint32_t result;
	uint64_t seed;
	unsigned width;
	unsigned size;
	unsigned offset;
	unsigned form;
	unsigned first;
	unsigned second;
	unsigned equal;
	unsigned total;
	unsigned long failures_before;
	int success;

	machine = malloc(sizeof(*machine));
	CHECK(machine != NULL);
	if (machine == NULL)
		return;

	total = (unsigned)(sizeof(sample_values) / sizeof(sample_values[0]));
	seed = 0x77c3e1U;
	for (width = 0;
	     width < 3;
	     width++) {
		size = 1U << width;
		mask = machine_mask(size);
		offset = atomic_offset(size);
		zc_buf_init(&text);
		zc_buf_printf(&text, "func $f global (i32 v1, i32 v2, i%u v3) -> i32 {\nb0:\n  v4 = cmpxchg.i%u [v1], [v2], v3 seq_cst seq_cst\n  ret v4\n}\n", size * 8, size * 8);
		zc_buf_putc(&text, 0);
		for (form = 0;
		     form < 2;
		     form++) {
			if (!atomic_prepare(&fx, (const char *)text.data, form, 1)) {
				fixture_close(&fx);
				continue;
			}

			semantic_functions++;
			failures_before = check_failures;
			for (first = 0;
			     first < total && check_failures == failures_before;
			     first++) {
				for (second = 0;
				     second < total && check_failures == failures_before;
				     second++) {
					for (equal = 0;
					     equal < 2;
					     equal++) {
						object = sample_values[first].low & mask;
						expected = sample_values[second].low & mask;
						if (equal)
							expected = object;

						desired = sample_values[(first + second + 3) % total].low & mask;
						success = (object & mask) == (expected & mask);

						/* The area before the run, and after it by the rule: a success writes the object, a failure writes the place. */
						atomic_pattern(area);
						atomic_put(area, offset, size, object);
						atomic_put(area, ATOMIC_PLACE_OFFSET, size, expected);
						memcpy(want, area, sizeof(want));
						if (success)
							atomic_put(want, offset, size, desired);
						else
							atomic_put(want, ATOMIC_PLACE_OFFSET, size, object);

						words[0] = MACHINE_POINTER + offset;
						words[1] = MACHINE_POINTER + ATOMIC_PLACE_OFFSET;
						words[2] = desired | (0xdeadbeefU & ~mask);
						sim_random(&seed);
						result = (uint32_t)(atomic_run(machine, &fx, area, words, 3, seed) >> 32);
						if (machine->failed || result != (uint32_t)success || memcmp(machine->memory + MACHINE_POINTER, want, ATOMIC_AREA) != 0) {
							printf("  cmpxchg, %u bytes, %s: object %08lx expected %08lx desired %08lx: result %08lx, the machine %s\n", size, form ? "allocated" : "lowered",
							       (unsigned long)object, (unsigned long)expected, (unsigned long)desired, (unsigned long)result, machine->failed ? "failed" : "ran");
							CHECK(0);
						}
					}
				}
			}

			fixture_close(&fx);
		}

		zc_buf_free(&text);
	}

	free(machine);
}

/* Runs the loops a front end makes for what the swap does not do in one step: a multiply and an add that starts from a stale expected value. */
static void
test_atomic_loop_semantics(void)
{
	static const char *const programs[2] = {
		"func $f global (i32 v1) -> i32 {\n  slot s0 size 4 align 4 taken\nb0:\n  v2 = slotaddr s0\n  v3 = atomic.load.i32 [v1] seq_cst\n  store.i32 [v2+0], v3 align 4\n  br b1\n"
		"b1:\n  v4 = load.i32 [v2+0] align 4\n  v5 = mul.i32 v4, 2\n  v6 = cmpxchg.i32 [v1], [v2], v5 seq_cst seq_cst\n  cbr v6, b2, b1\nb2:\n  ret v4\n}\n",
		"func $f global (i32 v1) -> i32 {\n  slot s0 size 4 align 4 taken\nb0:\n  v2 = slotaddr s0\n  v3 = atomic.load.i32 [v1] seq_cst\n  v7 = xor.i32 v3, 5\n  store.i32 [v2+0], v7 align 4\n  br b1\n"
		"b1:\n  v4 = load.i32 [v2+0] align 4\n  v5 = add.i32 v4, 3\n  v6 = cmpxchg.i32 [v1], [v2], v5 seq_cst seq_cst\n  cbr v6, b2, b1\nb2:\n  ret v4\n}\n"
	};
	struct fixture fx;
	struct machine *machine;
	unsigned char area[ATOMIC_AREA];
	unsigned char want[ATOMIC_AREA];
	uint32_t words[1];
	uint32_t object;
	uint32_t result;
	uint32_t after;
	uint64_t seed;
	unsigned program;
	unsigned form;
	unsigned number;
	unsigned total;
	unsigned long failures_before;

	machine = malloc(sizeof(*machine));
	CHECK(machine != NULL);
	if (machine == NULL)
		return;

	total = (unsigned)(sizeof(sample_values) / sizeof(sample_values[0]));
	seed = 0x31415926U;
	for (program = 0;
	     program < 2;
	     program++) {
		for (form = 0;
		     form < 2;
		     form++) {
			if (!atomic_prepare(&fx, programs[program], form, 0)) {
				fixture_close(&fx);
				continue;
			}

			semantic_functions++;
			failures_before = check_failures;
			for (number = 0;
			     number < total && check_failures == failures_before;
			     number++) {
				object = sample_values[number].low;
				after = object * 2U;
				if (program == 1)
					after = object + 3U;

				atomic_pattern(area);
				atomic_put(area, 4, 4, object);
				memcpy(want, area, sizeof(want));
				atomic_put(want, 4, 4, after);
				words[0] = MACHINE_POINTER + 4;
				sim_random(&seed);
				result = (uint32_t)(atomic_run(machine, &fx, area, words, 1, seed) >> 32);

				/* The loop gives back the value it changed, and the stale first try cost nothing. */
				if (machine->failed || result != object || memcmp(machine->memory + MACHINE_POINTER, want, ATOMIC_AREA) != 0) {
					printf("  atomic loop %u, %s: object %08lx: result %08lx, the machine %s\n", program, form ? "allocated" : "lowered", (unsigned long)object,
					       (unsigned long)result, machine->failed ? "failed" : "ran");
					CHECK(0);
				}
			}

			fixture_close(&fx);
		}
	}

	free(machine);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_lower_integer_binary();
	test_lower_multiply_division();
	test_lower_shift();
	test_lower_icmp();
	test_lower_branch_on_value();
	test_lower_conversions();
	test_lower_load_store_sizes();
	test_lower_globals();
	test_tls_local_exec();
	test_lower_calls();
	test_lower_narrow_extensions();
	test_lower_integer_pair_arithmetic();
	test_lower_integer_pair_shift();
	test_lower_integer_pair_compare();
	test_lower_integer_pair_convert();
	test_lower_integer_pair_memory();
	test_lower_integer_pair_call();
	test_lower_switch_table();
	test_lower_switch_chain();
	test_lower_struct_arguments();
	test_lower_struct_result();
	test_lower_block_memory();
	test_lower_alloca_and_stack();
	test_lower_variadic();
	test_lower_constant_address();
	test_lower_hard_float_moves();
	test_lower_soft_float_moves();
	test_lower_runtime_calls();
	test_lower_refusals();
	test_lower_frame_pointer();
	test_lower_boundaries();
	test_operand_info_every_opcode();
	test_successors();
	test_register_classes();
	test_lower_allocates_with_target_tables();
	test_pair_semantics();
	test_word_semantics();
	test_memory_semantics();
	test_switch_semantics();
	test_call_semantics();
	test_runtime_semantics();
	test_overaligned_slot();
	test_tls_offset();
	test_alloca_aligned();
	test_atomic_load_store();
	test_atomic_rmw();
	test_cmpxchg();
	test_fence_empty();
	test_atomic_wide();
	test_cas_operand_info();
	test_atomic_rmw_semantics();
	test_cmpxchg_semantics();
	test_atomic_loop_semantics();
	test_every_ir_opcode_covered();

	/* The semantic tests must have run the functions they build, on enough inputs. */
	printf("  semantic tests: %lu functions, %lu runs\n", semantic_functions, semantic_runs);
	CHECK(semantic_functions > 800);
	CHECK(semantic_runs > 150000);

	/* Prints the summary line the test runner reads. */
	status = check_report("test_m68k_isel");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
