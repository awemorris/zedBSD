/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of i386 floating point: the x87 sequences of arithmetic,
 * comparison and conversion at each CPU level, and the negation of software
 * floating point.
 *
 * The first tests are the text cases of test_i386_isel: an IR function is
 * lowered and its machine code is printed one instruction per line as
 * "block: OPCODE operands" and compared with a text written by hand from the
 * selection rules ("vN" is virtual register N, "%name" a physical register,
 * ".N" the width of the access in bytes, "sN" a frame slot).  The semantic
 * tests run the lowered function on a small machine that follows the Intel
 * manual (the x87 register stack, the control and status words, the flags
 * that sahf and fucomip set) and compare the answer with what C computes for
 * the same operation.
 *
 * Values referenced: [SDM1] Vol.1 8.1 "x87 FPU Execution Environment" (the
 * register stack, the control word and its rounding control, the status word
 * and its condition codes C0, C2, C3); [SDM2] Vol.2 FUCOMPP, FUCOMIP (the
 * flags they set: unordered 111, greater 000, less 001, equal 100 as ZF PF
 * CF), FNSTSW, SAHF, FNSTCW, FLDCW, FILD, FISTP (rounding by the control
 * word), FSTP (rounding to the store's width), FCHS.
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
#include "i386/i386.h"

/* The names of the MIR opcodes, indexed by the opcode. */
static const char *const opcode_names[I386_OP_LIMIT] = {
	"?",
	"MOV", "MOVSX", "MOVZX", "LEA",
	"ADD", "ADC", "SUB", "SBB", "AND", "OR", "XOR", "CMP", "TEST",
	"IMUL2", "IMUL3", "MUL1", "NEG", "NOT", "SHL", "SHR", "SAR", "SHLD", "SHRD",
	"CLTD", "IDIV", "DIV", "SETCC",
	"JCC", "JMP", "JMP_TABLE", "JT_TARGET", "CALL", "RET", "RET_POP",
	"PUSH", "POP", "ALLOCA_ADDR", "SP_ADJUST",
	"FLD", "FSTP", "FILD", "FISTP", "FARITH", "FCHS",
	"FUCOMPP", "FNSTSW_AX", "SAHF", "FUCOMIP", "FPOP", "FNSTCW", "FLDCW",
	"GOT_BASE",
	"XCHG", "LOCK_XADD", "LOCK_CMPXCHG", "LOCK_CMPXCHG8B", "LOCK_ARITH"
};

/* The names of the physical registers, indexed by the register number of the target. */
static const char *const register_names[9] = {
	"?", "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"
};

/* The suffixes of the condition codes, indexed by the code. */
static const char *const condition_names[16] = {
	"O", "NO", "B", "AE", "E", "NE", "BE", "A", "S", "NS", "P", "NP", "L", "GE", "LE", "G"
};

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

	/* The condition of a jump or a set and the mask of a return are not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == I386_JCC && position == 0) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == I386_SETCC && position == 1) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == I386_RET) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == I386_CALL) {
		zc_buf_printf(out, "{stack=%ld}", (long)operand->u.imm);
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

/* Parses IR text into a fresh module of the i386 target (its CPU level and floating-point choice are the ZC_FEAT_* bits of features); the lines end with NULL. */
static void
fixture_parse(
	struct fixture *fx,
	const char *const *lines,
	unsigned features)
{
	struct zc_buf text;
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	fx->log = tmpfile();
	zc_diag_init(&fx->diag, "test_i386_fp", fx->log);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_i386, &fx->diag);
	fx->module.features = features;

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
	int status;

	/* Lowers it as the code generator would. */
	fx->ir = fixture_function(fx, name);
	if (fx->ir == NULL)
		return;

	cg_func_init(&fx->func, &fx->arena, name);
	status = i386_lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, &i386_cg_target_ops);
	status = cg_verify(&fx->func, &i386_cg_target_ops, 0, &fx->diag);
	CHECK_I64(status, 0);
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

/* Lowers a function and compares its machine code with the expected lines; features are the ZC_FEAT_* bits of the module. */
static void
expect_function_with(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	unsigned features,
	int lower,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	int status;

	/* Reads the module, and runs the lowering of runtime operations when the case wants it. */
	fixture_parse(&fx, ir_lines, features);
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
	unsigned features,
	const char *words)
{
	struct fixture fx;
	char line[512];
	int status;
	int found;

	/* Reads the module. */
	fixture_parse(&fx, ir_lines, features);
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
	status = i386_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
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

/* The module features of each CPU level with hardware floating point, and of software floating point. */
#define LEVEL_386	0U
#define LEVEL_486	(ZC_FEAT_X86_486)
#define LEVEL_586	(ZC_FEAT_X86_486 | ZC_FEAT_X86_586)
#define LEVEL_686	(ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686)
#define LEVEL_SOFT	(ZC_FEAT_SOFT_FLOAT)

/* Checks arithmetic: each operation is a load of the first operand, the arithmetic instruction on the second in memory and a store of the width of the type; a negation is a load, a sign change and a store. */
static void
test_arithmetic_text(void)
{
	static const char *const double_ir[] = {
		"func $f global (f64 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = fadd.f64 v1, v2",
		"  v4 = fsub.f64 v3, v1",
		"  v5 = fmul.f64 v4, v2",
		"  v6 = fdiv.f64 v5, v3",
		"  v7 = fneg.f64 v6",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV [s0+0].4, v0.4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV [s0+4].4, v1.4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: MOV [s1+0].4, v2.4",
		"0: MOV v3.4, [%ebp+20].4",
		"0: MOV [s1+4].4, v3.4",
		"0: JMP b1",
		"1: FLD [s0+0].8, $8",
		"1: FARITH $0, [s1+0].8, $8",
		"1: FSTP [s2+0].8, $8",
		"1: FLD [s2+0].8, $8",
		"1: FARITH $1, [s0+0].8, $8",
		"1: FSTP [s3+0].8, $8",
		"1: FLD [s3+0].8, $8",
		"1: FARITH $2, [s1+0].8, $8",
		"1: FSTP [s4+0].8, $8",
		"1: FLD [s4+0].8, $8",
		"1: FARITH $3, [s2+0].8, $8",
		"1: FSTP [s5+0].8, $8",
		"1: FLD [s5+0].8, $8",
		"1: FCHS",
		"1: FSTP [s6+0].8, $8",
		"1: FLD [s6+0].8, $8",
		"1: RET mask=0",
		NULL
	};
	static const char *const float_ir[] = {
		"func $f global (f32 v1, f32 v2) -> f32 {",
		"b0:",
		"  v3 = fmul.f32 v1, v2",
		"  v4 = fneg.f32 v3",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const float_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV [s0+0].4, v0.4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV [s1+0].4, v1.4",
		"0: JMP b1",
		"1: FLD [s0+0].4, $4",
		"1: FARITH $2, [s1+0].4, $4",
		"1: FSTP [s2+0].4, $4",
		"1: FLD [s2+0].4, $4",
		"1: FCHS",
		"1: FSTP [s3+0].4, $4",
		"1: FLD [s3+0].4, $4",
		"1: RET mask=0",
		NULL
	};

	expect_function_with("double arithmetic", double_ir, "f", LEVEL_686, 0, double_expected);
	expect_function_with("float arithmetic", float_ir, "f", LEVEL_386, 0, float_expected);
}

/* Checks refusals: an unsigned 64-bit conversion is the call that the lowering of runtime operations makes, and is refused when it has not been made. */
static void
test_refusals(void)
{
	static const char *const to_float_ir[] = {
		"func $f global (i64 v1) -> f64 {",
		"b0:",
		"  v2 = uitofp.f64.i64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const to_integer_ir[] = {
		"func $f global (f64 v1) -> i64 {",
		"b0:",
		"  v2 = fptoui.i64.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const soft_add_ir[] = {
		"func $f global (f64 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = fadd.f64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};

	expect_refusal("unsigned 64-bit to floating", to_float_ir, "f", LEVEL_686, "lowering of runtime operations");
	expect_refusal("floating to unsigned 64-bit", to_integer_ir, "f", LEVEL_686, "lowering of runtime operations");
	expect_refusal("software addition", soft_add_ir, "f", LEVEL_SOFT, "lowering of runtime operations");
}

/* The machine code the entry block gives to two floating parameters (two doubles when double_params is set, else two floats): each word is loaded from the caller's stack and stored in the slot of its register. */
static const char *const entry_double_lines[] = {
	"0: MOV v1.4, [%ebp+8].4",
	"0: MOV [s0+0].4, v1.4",
	"0: MOV v2.4, [%ebp+12].4",
	"0: MOV [s0+4].4, v2.4",
	"0: MOV v3.4, [%ebp+16].4",
	"0: MOV [s1+0].4, v3.4",
	"0: MOV v4.4, [%ebp+20].4",
	"0: MOV [s1+4].4, v4.4",
	"0: JMP b1",
	NULL
};

/* The same for two floats, which take one word each. */
static const char *const entry_float_lines[] = {
	"0: MOV v1.4, [%ebp+8].4",
	"0: MOV [s0+0].4, v1.4",
	"0: MOV v2.4, [%ebp+12].4",
	"0: MOV [s1+0].4, v2.4",
	"0: JMP b1",
	NULL
};

/* Lowers a function of two floating parameters and compares it with the entry block those parameters have followed by the lines written for the rest. */
static void
expect_after_entry(
	const char *name,
	const char *const *ir_lines,
	unsigned features,
	int double_params,
	const char *const *body_lines)
{
	const char *lines[96];
	const char *const *entry;
	unsigned count;
	unsigned number;

	entry = entry_float_lines;
	if (double_params)
		entry = entry_double_lines;

	/* Joins the entry block and the body. */
	count = 0;
	for (number = 0;
	     entry[number] != NULL;
	     number++)
		lines[count++] = entry[number];

	for (number = 0;
	     body_lines[number] != NULL;
	     number++)
		lines[count++] = body_lines[number];

	lines[count] = NULL;
	expect_function_with(name, ir_lines, "f", features, 0, lines);
}

/* Checks comparison values: the right side is loaded first, the compare instruction of the level sets the flags, and the condition makes the 0 or 1; "less" exchanges the sides and equality and inequality read the parity flag too. */
static void
test_compare_value_text(void)
{
	static const char *const gt_ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fgt.f64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const gt_386[] = {
		"1: FLD [s1+0].8, $8",
		"1: FLD [s0+0].8, $8",
		"1: FUCOMPP",
		"1: FNSTSW_AX %eax.2",
		"1: SAHF %eax.2",
		"1: SETCC %eax.1, A",
		"1: MOVZX v0.4, %eax.1",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const ge_ir[] = {
		"func $f global (f32 v1, f32 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fge.f32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const ge_686[] = {
		"1: FLD [s1+0].4, $4",
		"1: FLD [s0+0].4, $4",
		"1: FUCOMIP $1",
		"1: FPOP",
		"1: SETCC %eax.1, AE",
		"1: MOVZX v0.4, %eax.1",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const lt_ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.flt.f64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const lt_486[] = {
		"1: FLD [s0+0].8, $8",
		"1: FLD [s1+0].8, $8",
		"1: FUCOMPP",
		"1: FNSTSW_AX %eax.2",
		"1: SAHF %eax.2",
		"1: SETCC %eax.1, A",
		"1: MOVZX v0.4, %eax.1",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const le_ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fle.f64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const le_686[] = {
		"1: FLD [s0+0].8, $8",
		"1: FLD [s1+0].8, $8",
		"1: FUCOMIP $1",
		"1: FPOP",
		"1: SETCC %eax.1, AE",
		"1: MOVZX v0.4, %eax.1",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const eq_ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.feq.f64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const eq_586[] = {
		"1: FLD [s1+0].8, $8",
		"1: FLD [s0+0].8, $8",
		"1: FUCOMPP",
		"1: FNSTSW_AX %eax.2",
		"1: SAHF %eax.2",
		"1: SETCC %eax.1, E",
		"1: MOVZX v0.4, %eax.1",
		"1: SETCC %eax.1, NP",
		"1: MOVZX v5.4, %eax.1",
		"1: AND v0.4, v5.4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const eq_686[] = {
		"1: FLD [s1+0].8, $8",
		"1: FLD [s0+0].8, $8",
		"1: FUCOMIP $1",
		"1: FPOP",
		"1: SETCC %eax.1, E",
		"1: MOVZX v0.4, %eax.1",
		"1: SETCC %eax.1, NP",
		"1: MOVZX v5.4, %eax.1",
		"1: AND v0.4, v5.4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const ne_ir[] = {
		"func $f global (f32 v1, f32 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fne.f32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const ne_386[] = {
		"1: FLD [s1+0].4, $4",
		"1: FLD [s0+0].4, $4",
		"1: FUCOMPP",
		"1: FNSTSW_AX %eax.2",
		"1: SAHF %eax.2",
		"1: SETCC %eax.1, NE",
		"1: MOVZX v0.4, %eax.1",
		"1: SETCC %eax.1, P",
		"1: MOVZX v3.4, %eax.1",
		"1: OR v0.4, v3.4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};

	expect_after_entry("greater at 386", gt_ir, LEVEL_386, 1, gt_386);
	expect_after_entry("greater or equal at 686, float", ge_ir, LEVEL_686, 0, ge_686);
	expect_after_entry("less at 486", lt_ir, LEVEL_486, 1, lt_486);
	expect_after_entry("less or equal at 686", le_ir, LEVEL_686, 1, le_686);
	expect_after_entry("equal at 586", eq_ir, LEVEL_586, 1, eq_586);
	expect_after_entry("equal at 686", eq_ir, LEVEL_686, 1, eq_686);
	expect_after_entry("not equal at 386, float", ne_ir, LEVEL_386, 0, ne_386);
}

/* Checks comparison branches: a comparison whose only use is the branch after it jumps on the flags, with the condition made false by an unordered pair, and equality and inequality test the parity flag first. */
static void
test_compare_branch_text(void)
{
	static const char *const lt_ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.flt.f64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const lt_686[] = {
		"1: FLD [s0+0].8, $8",
		"1: FLD [s1+0].8, $8",
		"1: FUCOMIP $1",
		"1: FPOP",
		"1: JCC A, b2",
		"1: JMP b3",
		"2: MOV %eax.4, $1",
		"2: RET mask=1",
		"3: MOV %eax.4, $0",
		"3: RET mask=1",
		NULL
	};
	static const char *const ge_ir[] = {
		"func $f global (f32 v1, f32 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fge.f32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const ge_386[] = {
		"1: FLD [s1+0].4, $4",
		"1: FLD [s0+0].4, $4",
		"1: FUCOMPP",
		"1: FNSTSW_AX %eax.2",
		"1: SAHF %eax.2",
		"1: JCC AE, b2",
		"1: JMP b3",
		"2: MOV %eax.4, $1",
		"2: RET mask=1",
		"3: MOV %eax.4, $0",
		"3: RET mask=1",
		NULL
	};
	static const char *const eq_ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.feq.f64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const eq_586[] = {
		"1: FLD [s1+0].8, $8",
		"1: FLD [s0+0].8, $8",
		"1: FUCOMPP",
		"1: FNSTSW_AX %eax.2",
		"1: SAHF %eax.2",
		"1: JCC P, b3",
		"1: JCC E, b2",
		"1: JMP b3",
		"2: MOV %eax.4, $1",
		"2: RET mask=1",
		"3: MOV %eax.4, $0",
		"3: RET mask=1",
		NULL
	};
	static const char *const ne_ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fne.f64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const ne_686[] = {
		"1: FLD [s1+0].8, $8",
		"1: FLD [s0+0].8, $8",
		"1: FUCOMIP $1",
		"1: FPOP",
		"1: JCC P, b2",
		"1: JCC NE, b2",
		"1: JMP b3",
		"2: MOV %eax.4, $1",
		"2: RET mask=1",
		"3: MOV %eax.4, $0",
		"3: RET mask=1",
		NULL
	};
	static const char *const used_twice_ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fgt.f64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const used_twice_386[] = {
		"1: FLD [s1+0].8, $8",
		"1: FLD [s0+0].8, $8",
		"1: FUCOMPP",
		"1: FNSTSW_AX %eax.2",
		"1: SAHF %eax.2",
		"1: SETCC %eax.1, A",
		"1: MOVZX v0.4, %eax.1",
		"1: TEST v0.4, v0.4",
		"1: JCC NE, b2",
		"1: JMP b3",
		"2: MOV %eax.4, v0.4",
		"2: RET mask=1",
		"3: MOV %eax.4, $0",
		"3: RET mask=1",
		NULL
	};

	expect_after_entry("less branch at 686", lt_ir, LEVEL_686, 1, lt_686);
	expect_after_entry("greater or equal branch at 386, float", ge_ir, LEVEL_386, 0, ge_386);
	expect_after_entry("equal branch at 586", eq_ir, LEVEL_586, 1, eq_586);
	expect_after_entry("not equal branch at 686", ne_ir, LEVEL_686, 1, ne_686);
	expect_after_entry("comparison used twice is not fused", used_twice_ir, LEVEL_386, 1, used_twice_386);
}

/* Checks integer to floating conversions: the integer goes to a slot of its own (a narrow one extended first) and is loaded with the integer load of its width; an unsigned 32-bit value gets a zero high word and is loaded as 64 bits. */
static void
test_to_float_text(void)
{
	static const char *const signed32_ir[] = {
		"func $f global (i32 v1) -> f64 {",
		"b0:",
		"  v2 = sitofp.f64.i32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const signed32_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV [s1+0].4, v0.4",
		"1: FILD [s1+0].4, $4",
		"1: FSTP [s0+0].8, $8",
		"1: FLD [s0+0].8, $8",
		"1: RET mask=0",
		NULL
	};
	static const char *const unsigned32_ir[] = {
		"func $f global (i32 v1) -> f32 {",
		"b0:",
		"  v2 = uitofp.f32.i32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const unsigned32_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV [s1+0].4, v0.4",
		"1: MOV [s1+4].4, $0",
		"1: FILD [s1+0].8, $8",
		"1: FSTP [s0+0].4, $4",
		"1: FLD [s0+0].4, $4",
		"1: RET mask=0",
		NULL
	};
	static const char *const signed64_ir[] = {
		"func $f global (i64 v1) -> f64 {",
		"b0:",
		"  v2 = sitofp.f64.i64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const signed64_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: MOV [s1+0].4, v0.4",
		"1: MOV [s1+4].4, v1.4",
		"1: FILD [s1+0].8, $8",
		"1: FSTP [s0+0].8, $8",
		"1: FLD [s0+0].8, $8",
		"1: RET mask=0",
		NULL
	};
	static const char *const narrow_ir[] = {
		"func $f global (i16 v1, i8 v2) -> f64 {",
		"b0:",
		"  v3 = sitofp.f64.i16 v1",
		"  v4 = uitofp.f64.i8 v2",
		"  v5 = sitofp.f64.i8 v2",
		"  v6 = fadd.f64 v3, v4",
		"  v7 = fadd.f64 v6, v5",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MOVZX v0.4, [%ebp+8].2",
		"0: MOVZX v1.4, [%ebp+12].1",
		"0: JMP b1",
		"1: MOVSX v2.4, v0.2",
		"1: MOV [s5+0].4, v2.4",
		"1: FILD [s5+0].4, $4",
		"1: FSTP [s0+0].8, $8",
		"1: MOV v3.4, v1.4",
		"1: AND v3.4, $255",
		"1: MOV [s6+0].4, v3.4",
		"1: MOV [s6+4].4, $0",
		"1: FILD [s6+0].8, $8",
		"1: FSTP [s1+0].8, $8",
		"1: MOV v4.4, v1.4",
		"1: SHL v4.4, $24",
		"1: SAR v4.4, $24",
		"1: MOV [s7+0].4, v4.4",
		"1: FILD [s7+0].4, $4",
		"1: FSTP [s2+0].8, $8",
		"1: FLD [s0+0].8, $8",
		"1: FARITH $0, [s1+0].8, $8",
		"1: FSTP [s3+0].8, $8",
		"1: FLD [s3+0].8, $8",
		"1: FARITH $0, [s2+0].8, $8",
		"1: FSTP [s4+0].8, $8",
		"1: FLD [s4+0].8, $8",
		"1: RET mask=0",
		NULL
	};

	expect_function_with("signed 32-bit to double", signed32_ir, "f", LEVEL_386, 0, signed32_expected);
	expect_function_with("unsigned 32-bit to float", unsigned32_ir, "f", LEVEL_686, 0, unsigned32_expected);
	expect_function_with("signed 64-bit to double", signed64_ir, "f", LEVEL_686, 0, signed64_expected);
	expect_function_with("narrow to double", narrow_ir, "f", LEVEL_686, 0, narrow_expected);
}

/* Checks conversions of constants: an integer constant is written to the slot as it is, a narrow one extended from its width by the signedness of the conversion, and a 64-bit one in its two words. */
static void
test_constant_to_float_text(void)
{
	static const char *const ir[] = {
		"func $f global () -> f64 {",
		"b0:",
		"  v1 = sitofp.f64.i32 -2",
		"  v2 = uitofp.f64.i32 -2",
		"  v3 = sitofp.f64.i16 -2",
		"  v4 = uitofp.f64.i8 -2",
		"  v5 = sitofp.f64.i64 -4294967297",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: MOV [s5+0].4, $-2",
		"1: FILD [s5+0].4, $4",
		"1: FSTP [s0+0].8, $8",
		"1: MOV [s6+0].4, $-2",
		"1: MOV [s6+4].4, $0",
		"1: FILD [s6+0].8, $8",
		"1: FSTP [s1+0].8, $8",
		"1: MOV [s7+0].4, $-2",
		"1: FILD [s7+0].4, $4",
		"1: FSTP [s2+0].8, $8",
		"1: MOV [s8+0].4, $254",
		"1: MOV [s8+4].4, $0",
		"1: FILD [s8+0].8, $8",
		"1: FSTP [s3+0].8, $8",
		"1: MOV [s9+0].4, $-1",
		"1: MOV [s9+4].4, $-2",
		"1: FILD [s9+0].8, $8",
		"1: FSTP [s4+0].8, $8",
		"1: FLD [s4+0].8, $8",
		"1: RET mask=0",
		NULL
	};

	expect_function_with("constants to double", ir, "f", LEVEL_686, 0, expected);
}

/* Checks floating to integer conversions: the control word is saved, set to round toward zero for the one store and restored; a signed result of up to 32 bits is stored as 32 bits, an unsigned one and a 64-bit one as 64 bits. */
static void
test_to_integer_text(void)
{
	static const char *const signed32_ir[] = {
		"func $f global (f64 v1) -> i32 {",
		"b0:",
		"  v2 = fptosi.i32.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const signed32_expected[] = {
		"0: MOV v1.4, [%ebp+8].4",
		"0: MOV [s0+0].4, v1.4",
		"0: MOV v2.4, [%ebp+12].4",
		"0: MOV [s0+4].4, v2.4",
		"0: JMP b1",
		"1: FNSTCW [s1+0].2",
		"1: MOVZX v3.4, [s1+0].2",
		"1: OR v3.4, $3072",
		"1: MOV [s1+2].2, v3.2",
		"1: FLDCW [s1+2].2",
		"1: FLD [s0+0].8, $8",
		"1: FISTP [s1+8].4, $4",
		"1: FLDCW [s1+0].2",
		"1: MOV v0.4, [s1+8].4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const unsigned32_ir[] = {
		"func $f global (f32 v1) -> i32 {",
		"b0:",
		"  v2 = fptoui.i32.f32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const unsigned32_expected[] = {
		"0: MOV v1.4, [%ebp+8].4",
		"0: MOV [s0+0].4, v1.4",
		"0: JMP b1",
		"1: FNSTCW [s1+0].2",
		"1: MOVZX v2.4, [s1+0].2",
		"1: OR v2.4, $3072",
		"1: MOV [s1+2].2, v2.2",
		"1: FLDCW [s1+2].2",
		"1: FLD [s0+0].4, $4",
		"1: FISTP [s1+8].8, $8",
		"1: FLDCW [s1+0].2",
		"1: MOV v0.4, [s1+8].4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const signed64_ir[] = {
		"func $f global (f64 v1) -> i64 {",
		"b0:",
		"  v2 = fptosi.i64.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const signed64_expected[] = {
		"0: MOV v2.4, [%ebp+8].4",
		"0: MOV [s0+0].4, v2.4",
		"0: MOV v3.4, [%ebp+12].4",
		"0: MOV [s0+4].4, v3.4",
		"0: JMP b1",
		"1: FNSTCW [s1+0].2",
		"1: MOVZX v4.4, [s1+0].2",
		"1: OR v4.4, $3072",
		"1: MOV [s1+2].2, v4.2",
		"1: FLDCW [s1+2].2",
		"1: FLD [s0+0].8, $8",
		"1: FISTP [s1+8].8, $8",
		"1: FLDCW [s1+0].2",
		"1: MOV v0.4, [s1+8].4",
		"1: MOV v1.4, [s1+12].4",
		"1: MOV %eax.4, v0.4",
		"1: MOV %edx.4, v1.4",
		"1: RET mask=3",
		NULL
	};

	expect_function_with("double to signed 32-bit", signed32_ir, "f", LEVEL_386, 0, signed32_expected);
	expect_function_with("float to unsigned 32-bit", unsigned32_ir, "f", LEVEL_686, 0, unsigned32_expected);
	expect_function_with("double to signed 64-bit", signed64_ir, "f", LEVEL_686, 0, signed64_expected);
}

/* Checks conversions between the two widths of float: a load of the source's width and a store of the result's. */
static void
test_float_width_text(void)
{
	static const char *const extend_ir[] = {
		"func $f global (f32 v1) -> f64 {",
		"b0:",
		"  v2 = fpext.f64.f32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const extend_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV [s0+0].4, v0.4",
		"0: JMP b1",
		"1: FLD [s0+0].4, $4",
		"1: FSTP [s1+0].8, $8",
		"1: FLD [s1+0].8, $8",
		"1: RET mask=0",
		NULL
	};
	static const char *const truncate_ir[] = {
		"func $f global (f64 v1) -> f32 {",
		"b0:",
		"  v2 = fptrunc.f32.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const truncate_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV [s0+0].4, v0.4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV [s0+4].4, v1.4",
		"0: JMP b1",
		"1: FLD [s0+0].8, $8",
		"1: FSTP [s1+0].4, $4",
		"1: FLD [s1+0].4, $4",
		"1: RET mask=0",
		NULL
	};

	expect_function_with("float to double", extend_ir, "f", LEVEL_386, 0, extend_expected);
	expect_function_with("double to float", truncate_ir, "f", LEVEL_686, 0, truncate_expected);
}

/* Checks the negation of software floating point: the sign bit of a float, or of the high word of a double, is flipped in a register. */
static void
test_soft_negation_text(void)
{
	static const char *const float_ir[] = {
		"func $f global (f32 v1) -> f32 {",
		"b0:",
		"  v2 = fneg.f32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const float_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV v1.4, v0.4",
		"1: XOR v1.4, $-2147483648",
		"1: MOV %eax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const double_ir[] = {
		"func $f global (f64 v1) -> f64 {",
		"b0:",
		"  v2 = fneg.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: MOV v2.4, v0.4",
		"1: MOV v3.4, v1.4",
		"1: XOR v3.4, $-2147483648",
		"1: MOV %eax.4, v2.4",
		"1: MOV %edx.4, v3.4",
		"1: RET mask=3",
		NULL
	};

	expect_function_with("soft float negation", float_ir, "f", LEVEL_SOFT, 0, float_expected);
	expect_function_with("soft double negation", double_ir, "f", LEVEL_SOFT, 0, double_expected);
}

/*
 * A small machine that runs the MIR of a lowered function before allocation.
 *
 * Its instructions follow the Intel manual, not the selection: the x87
 * register stack of eight entries, which holds more precision than a double
 * and rounds only when a value is stored; the control word and its rounding
 * control, which decide how an integer store rounds; the status word and the
 * condition codes a compare sets; and the flags that sahf and fucomip load,
 * and the ones an exclusive or, an and or an or leaves.  A condition that
 * reads flags a preceding instruction left undefined is a failure, so a
 * sequence that spoils the flags between the compare and the jump is found.
 * The functions run on many inputs and the answer is compared with what C
 * computes for the same operation.
 */

/* How many functions and how many runs of them the semantic tests have made; main reports them and checks that they ran. */
static unsigned long semantic_functions;
static unsigned long semantic_runs;

/* The size of the memory of the machine, the address its frame pointer holds, and where the frame slots are kept. */
#define MACHINE_SIZE		8192U
#define MACHINE_FRAME		4096U
#define MACHINE_SLOT_BASE	1024U
#define MACHINE_SLOT_STRIDE	32U

/* The x87 control word after reset: all exceptions masked, extended precision, round to nearest. */
#define MACHINE_RESET_CONTROL	0x037fU

/* The state of the machine. */
struct machine {
	uint32_t reg[1024];
	long double stack[8];
	unsigned depth;
	unsigned control;
	unsigned c0;
	unsigned c2;
	unsigned c3;
	unsigned zero;
	unsigned sign;
	unsigned parity;
	unsigned carry;
	unsigned overflow;
	int flags_valid;
	unsigned char memory[MACHINE_SIZE];
	int failed;
};

/* Returns the address an operand of memory names, or sets the failure. */
static uint32_t
machine_address(
	struct machine *machine,
	const struct cg_operand *operand)
{
	uint32_t address;

	/* Only a frame slot or a register with a displacement is memory here. */
	if (operand->kind != CG_OPD_MEM || operand->u.mem.symbol != 0) {
		machine->failed = 1;
		return 0;
	}

	address = (uint32_t)operand->u.mem.disp;
	if (operand->u.mem.slot >= 0)
		address += MACHINE_SLOT_BASE + MACHINE_SLOT_STRIDE * (uint32_t)operand->u.mem.slot;
	else if (operand->u.mem.base != CG_REG_NONE)
		address += machine->reg[operand->u.mem.base];

	if (address + operand->size > MACHINE_SIZE) {
		machine->failed = 1;
		return 0;
	}

	return address;
}

/* Reads one operand as an unsigned value of the operand's width. */
static uint32_t
machine_read(
	struct machine *machine,
	const struct cg_operand *operand)
{
	uint32_t address;
	uint32_t value;
	unsigned number;

	/* A register holds its low bytes in the width of the access. */
	if (operand->kind == CG_OPD_REG) {
		value = machine->reg[operand->u.reg];
		if (operand->size == 1)
			value &= 0xffU;
		else if (operand->size == 2)
			value &= 0xffffU;

		return value;
	}

	/* A constant is its low 32 bits. */
	if (operand->kind == CG_OPD_IMM)
		return (uint32_t)operand->u.imm;

	/* Memory is little endian. */
	address = machine_address(machine, operand);
	value = 0;
	for (number = 0;
	     number < operand->size && number < 4;
	     number++)
		value |= (uint32_t)machine->memory[address + number] << (8 * number);

	/* Succeeded: the value. */
	return value;
}

/* Writes one operand: a byte or half register write keeps the rest of the register. */
static void
machine_write(
	struct machine *machine,
	const struct cg_operand *operand,
	uint32_t value)
{
	uint32_t address;
	unsigned number;

	/* A register write of a byte or a half leaves the upper bits as they were. */
	if (operand->kind == CG_OPD_REG) {
		if (operand->size == 1)
			machine->reg[operand->u.reg] = (machine->reg[operand->u.reg] & 0xffffff00U) | (value & 0xffU);
		else if (operand->size == 2)
			machine->reg[operand->u.reg] = (machine->reg[operand->u.reg] & 0xffff0000U) | (value & 0xffffU);
		else
			machine->reg[operand->u.reg] = value;

		return;
	}

	/* Memory is little endian. */
	address = machine_address(machine, operand);
	if (machine->failed)
		return;

	for (number = 0;
	     number < operand->size && number < 4;
	     number++)
		machine->memory[address + number] = (unsigned char)(value >> (8 * number));
}

/* Tells whether a condition code holds for the flags; an undefined flag is a failure. */
static int
machine_condition(
	struct machine *machine,
	unsigned condition)
{
	/* A condition reads flags that a compare, sahf or a logic instruction has just defined. */
	if (!machine->flags_valid) {
		machine->failed = 1;
		return 0;
	}

	/* Each code reads the flags as the manual's table says. */
	switch (condition) {
	case I386_CC_B:
		return machine->carry != 0;

	case I386_CC_AE:
		return machine->carry == 0;

	case I386_CC_E:
		return machine->zero != 0;

	case I386_CC_NE:
		return machine->zero == 0;

	case I386_CC_BE:
		return machine->carry != 0 || machine->zero != 0;

	case I386_CC_A:
		return machine->carry == 0 && machine->zero == 0;

	case I386_CC_P:
		return machine->parity != 0;

	case I386_CC_NP:
		return machine->parity == 0;

	default:
		machine->failed = 1;
		return 0;
	}
}

/* Sets the flags a logic instruction sets from its 32-bit result: the carry and overflow are cleared. */
static void
machine_logic_flags(
	struct machine *machine,
	uint32_t result)
{
	unsigned bits;
	unsigned count;

	/* The parity flag is set when the low byte has an even number of one bits. */
	bits = result & 0xffU;
	count = 0;
	while (bits != 0) {
		count += bits & 1U;
		bits >>= 1;
	}

	machine->zero = 0;
	if (result == 0)
		machine->zero = 1;

	machine->sign = (result >> 31) & 1U;
	machine->parity = (count & 1U) == 0;
	machine->carry = 0;
	machine->overflow = 0;
	machine->flags_valid = 1;
}

/* Reads a float or a double from memory as the x87 loads it. */
static long double
machine_load_float(
	struct machine *machine,
	const struct cg_operand *operand)
{
	uint32_t address;
	float single;
	double twice;

	address = machine_address(machine, operand);
	if (machine->failed)
		return 0;

	if (operand->size == 4) {
		memcpy(&single, &machine->memory[address], 4);
		return (long double)single;
	}

	if (operand->size != 8) {
		machine->failed = 1;
		return 0;
	}

	memcpy(&twice, &machine->memory[address], 8);
	return (long double)twice;
}

/* Writes a float or a double to memory, rounding as the store of that width does. */
static void
machine_store_float(
	struct machine *machine,
	const struct cg_operand *operand,
	long double value)
{
	uint32_t address;
	float single;
	double twice;

	address = machine_address(machine, operand);
	if (machine->failed)
		return;

	if (operand->size == 4) {
		single = (float)value;
		memcpy(&machine->memory[address], &single, 4);
		return;
	}

	if (operand->size != 8) {
		machine->failed = 1;
		return;
	}

	twice = (double)value;
	memcpy(&machine->memory[address], &twice, 8);
}

/* Pushes onto the x87 stack: the stack of eight entries is never allowed to overflow. */
static void
machine_push(
	struct machine *machine,
	long double value)
{
	if (machine->depth >= 8) {
		machine->failed = 1;
		return;
	}

	machine->stack[machine->depth] = value;
	machine->depth++;
}

/* Pops the x87 stack and returns the value; an empty stack is a failure. */
static long double
machine_pop(
	struct machine *machine)
{
	if (machine->depth == 0) {
		machine->failed = 1;
		return 0;
	}

	machine->depth--;
	return machine->stack[machine->depth];
}

/* Rounds a value to an integer by the rounding control of the control word: round to nearest even (0) or toward zero (3). */
static int64_t
machine_round(
	struct machine *machine,
	long double value)
{
	long double rest;
	int64_t whole;
	unsigned mode;

	/* A value outside the range of the integers is out of what the tests ask for. */
	if (value != value || value > 9.0e18L || value < -9.0e18L) {
		machine->failed = 1;
		return 0;
	}

	/* The conversion truncates; round to nearest then adjusts by the part that was cut. */
	whole = (int64_t)value;
	mode = (machine->control >> 10) & 3U;
	if (mode == 3)
		return whole;

	if (mode != 0) {
		machine->failed = 1;
		return 0;
	}

	rest = value - (long double)whole;
	if (rest > 0.5L || (rest == 0.5L && (whole & 1) != 0))
		whole++;
	else if (rest < -0.5L || (rest == -0.5L && (whole & 1) != 0))
		whole--;

	return whole;
}

/* Compares the top of the stack with the one below it and sets the condition codes: unordered 111, greater 000, less 001 and equal 100 as C3, C2 and C0. */
static void
machine_compare(
	struct machine *machine)
{
	long double top;
	long double below;

	if (machine->depth < 2) {
		machine->failed = 1;
		return;
	}

	top = machine->stack[machine->depth - 1];
	below = machine->stack[machine->depth - 2];
	machine->c0 = 0;
	machine->c2 = 0;
	machine->c3 = 0;
	if (top != top || below != below) {
		machine->c0 = 1;
		machine->c2 = 1;
		machine->c3 = 1;
	} else if (top < below) {
		machine->c0 = 1;
	} else if (top == below) {
		machine->c3 = 1;
	}
}

/* Runs one instruction; returns 1 to go on and 0 after a return, and sets the block to jump to when it jumps. */
static int
machine_step(
	struct machine *machine,
	const struct cg_inst *inst,
	uint32_t *next_block,
	int *jumped)
{
	long double value;
	long double operand;
	uint32_t left;
	uint32_t right;
	uint32_t result;
	uint32_t status;
	uint32_t address;
	int64_t integer;
	struct cg_operand high_operand;

	*jumped = 0;

	/* Runs the instruction by its opcode. */
	switch (inst->opcode) {
	case I386_MOV:
	case I386_MOVZX:
		machine_write(machine, &inst->op[0], machine_read(machine, &inst->op[1]));
		break;

	case I386_MOVSX:
		right = machine_read(machine, &inst->op[1]);
		if (inst->op[1].size == 1)
			right = (uint32_t)(int32_t)(int8_t)right;
		else
			right = (uint32_t)(int32_t)(int16_t)right;

		machine_write(machine, &inst->op[0], right);
		break;

	case I386_AND:
	case I386_OR:
	case I386_XOR:
		left = machine_read(machine, &inst->op[0]);
		right = machine_read(machine, &inst->op[1]);
		if (inst->opcode == I386_OR)
			result = left | right;
		else if (inst->opcode == I386_XOR)
			result = left ^ right;
		else
			result = left & right;

		machine_logic_flags(machine, result);
		machine_write(machine, &inst->op[0], result);
		break;

	case I386_SHL:
		/* The flags of a shift are not what the sequences rely on; they are made undefined. */
		machine->flags_valid = 0;
		machine_write(machine, &inst->op[0], machine_read(machine, &inst->op[0]) << (machine_read(machine, &inst->op[1]) & 31U));
		break;

	case I386_SAR:
		machine->flags_valid = 0;
		machine_write(machine, &inst->op[0], (uint32_t)((int32_t)machine_read(machine, &inst->op[0]) >> (machine_read(machine, &inst->op[1]) & 31U)));
		break;

	case I386_SETCC:
		result = (uint32_t)(machine_condition(machine, (unsigned)inst->op[1].u.imm) != 0);
		machine_write(machine, &inst->op[0], result);
		break;

	case I386_JCC:
		/* The x87 stack is empty at the end of every block. */
		if (machine->depth != 0)
			machine->failed = 1;

		if (machine_condition(machine, (unsigned)inst->op[0].u.imm)) {
			*next_block = inst->op[1].u.block;
			*jumped = 1;
		}
		break;

	case I386_JMP:
		if (machine->depth != 0)
			machine->failed = 1;

		*next_block = inst->op[0].u.block;
		*jumped = 1;
		break;

	case I386_RET:
		/* A float comes back on the stack, anything else leaves it empty. */
		if (inst->op[0].u.imm == 0 && machine->depth != 1)
			machine->failed = 1;

		if (inst->op[0].u.imm != 0 && machine->depth != 0)
			machine->failed = 1;

		return 0;

	case I386_FLD:
		/* The immediate says how wide the memory is. */
		if ((int64_t)inst->op[0].size != inst->op[1].u.imm)
			machine->failed = 1;

		machine_push(machine, machine_load_float(machine, &inst->op[0]));
		break;

	case I386_FSTP:
		if ((int64_t)inst->op[0].size != inst->op[1].u.imm)
			machine->failed = 1;

		value = machine_pop(machine);
		machine_store_float(machine, &inst->op[0], value);
		break;

	case I386_FILD:
		/* An integer of 32 or 64 bits is loaded exactly. */
		address = machine_address(machine, &inst->op[0]);
		if (machine->failed)
			break;

		if (inst->op[0].size == 4) {
			left = machine_read(machine, &inst->op[0]);
			machine_push(machine, (long double)(int32_t)left);
		} else if (inst->op[0].size == 8) {
			/* The two words of the 64-bit integer, the low one first. */
			left = machine_read(machine, &inst->op[0]);
			high_operand = inst->op[0];
			high_operand.size = 4;
			high_operand.u.mem.disp += 4;
			right = machine_read(machine, &high_operand);
			integer = (int64_t)(((uint64_t)right << 32) | (uint64_t)left);
			machine_push(machine, (long double)integer);
		} else {
			machine->failed = 1;
		}
		break;

	case I386_FISTP:
		/* The rounding control of the control word decides how the value becomes an integer. */
		address = machine_address(machine, &inst->op[0]);
		integer = machine_round(machine, machine_pop(machine));
		if (machine->failed)
			break;

		for (left = 0;
		     left < inst->op[0].size;
		     left++)
			machine->memory[address + left] = (unsigned char)((uint64_t)integer >> (8 * left));
		break;

	case I386_FARITH:
		/* The stack top is the left side, the memory the right one. */
		operand = machine_load_float(machine, &inst->op[1]);
		if (machine->depth == 0) {
			machine->failed = 1;
			break;
		}

		value = machine->stack[machine->depth - 1];
		switch (inst->op[0].u.imm) {
		case I386_FARITH_ADD:
			value = value + operand;
			break;

		case I386_FARITH_SUB:
			value = value - operand;
			break;

		case I386_FARITH_MUL:
			value = value * operand;
			break;

		case I386_FARITH_DIV:
			value = value / operand;
			break;

		default:
			machine->failed = 1;
			break;
		}

		machine->stack[machine->depth - 1] = value;
		break;

	case I386_FCHS:
		if (machine->depth == 0) {
			machine->failed = 1;
			break;
		}

		machine->stack[machine->depth - 1] = -machine->stack[machine->depth - 1];
		break;

	case I386_FUCOMPP:
		machine_compare(machine);
		machine_pop(machine);
		machine_pop(machine);
		break;

	case I386_FUCOMIP:
		/* The flags are set from the comparison with the entry below the top; the overflow and sign flags are cleared. */
		if (inst->op[0].u.imm != 1) {
			machine->failed = 1;
			break;
		}

		machine_compare(machine);
		machine->carry = machine->c0;
		machine->parity = machine->c2;
		machine->zero = machine->c3;
		machine->sign = 0;
		machine->overflow = 0;
		machine->flags_valid = 1;
		machine_pop(machine);
		break;

	case I386_FPOP:
		machine_pop(machine);
		break;

	case I386_FNSTSW_AX:
		/* The status word has C0 at bit 8, C2 at bit 10, the top of the stack at bits 11 to 13 and C3 at bit 14. */
		status = (machine->c0 << 8) | (machine->c2 << 10) | (((8U - machine->depth) & 7U) << 11) | (machine->c3 << 14);
		machine_write(machine, &inst->op[0], status);
		break;

	case I386_SAHF:
		/* The carry, parity, zero and sign flags come from bits 0, 2, 6 and 7 of ah. */
		status = (machine->reg[I386_EAX] >> 8) & 0xffU;
		machine->carry = status & 1U;
		machine->parity = (status >> 2) & 1U;
		machine->zero = (status >> 6) & 1U;
		machine->sign = (status >> 7) & 1U;
		machine->overflow = 0;
		machine->flags_valid = 1;
		break;

	case I386_FNSTCW:
		machine_write(machine, &inst->op[0], machine->control);
		break;

	case I386_FLDCW:
		machine->control = machine_read(machine, &inst->op[0]);
		break;

	default:
		machine->failed = 1;
		break;
	}

	/* Succeeded: the next instruction. */
	return 1;
}

/* Runs a lowered function on the argument words; the answer is in the registers eax and edx, and on the top of the x87 stack for a float. */
static void
machine_run(
	struct machine *machine,
	const struct cg_func *func,
	const uint32_t *words,
	unsigned word_count)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t next_block;
	unsigned steps;
	unsigned number;
	int jumped;
	int going;

	/* Starts with every register zero, the reset control word, the frame pointer in the memory and the arguments above the return address. */
	memset(machine, 0, sizeof(*machine));
	machine->control = MACHINE_RESET_CONTROL;
	machine->reg[I386_EBP] = MACHINE_FRAME;
	for (number = 0;
	     number < word_count;
	     number++) {
		machine->memory[MACHINE_FRAME + 8 + 4 * number] = (unsigned char)words[number];
		machine->memory[MACHINE_FRAME + 9 + 4 * number] = (unsigned char)(words[number] >> 8);
		machine->memory[MACHINE_FRAME + 10 + 4 * number] = (unsigned char)(words[number] >> 16);
		machine->memory[MACHINE_FRAME + 11 + 4 * number] = (unsigned char)(words[number] >> 24);
	}

	/* Follows the jumps from the entry block until a return. */
	block_number = 0;
	steps = 0;
	going = 1;
	while (going && !machine->failed && steps < 10000) {
		block = cg_block_at(func, block_number);
		jumped = 0;
		next_block = 0;
		for (inst_number = 0;
		     inst_number < cg_inst_count(block) && going && !jumped && !machine->failed;
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			going = machine_step(machine, inst, &next_block, &jumped);
			steps++;
		}

		if (jumped)
			block_number = next_block;
		else if (going)
			machine->failed = 1;
	}

	if (steps >= 10000)
		machine->failed = 1;
}

/* The kinds of operation a semantic case runs. */
enum sem_kind {
	SEM_ARITHMETIC,
	SEM_NEGATE,
	SEM_COMPARE,
	SEM_COMPARE_BRANCH,
	SEM_SITOFP,
	SEM_UITOFP,
	SEM_FPTOSI,
	SEM_FPTOUI,
	SEM_FPEXT,
	SEM_FPTRUNC
};

/* One function to build, run and check: the operation, the name of it in the IR, the width in bytes of its floating operand and the width in bits of its integer operand or result. */
struct sem_spec {
	enum sem_kind kind;
	const char *name;
	unsigned width;
	unsigned bits;
};

/* The operands the semantic cases run on, set once: the floating ones and the integers as two halves each, so that the tables hold no 64-bit constant. */
#define SAMPLE_FLOATS	27U
static double sample_floats[SAMPLE_FLOATS];

struct sample_integer {
	uint32_t high;
	uint32_t low;
};

static const struct sample_integer sample_integers[] = {
	{ 0x00000000UL, 0x00000000UL }, { 0x00000000UL, 0x00000001UL }, { 0xffffffffUL, 0xffffffffUL }, { 0x00000000UL, 0x00000002UL },
	{ 0x00000000UL, 0x0000007fUL }, { 0x00000000UL, 0x00000080UL }, { 0x00000000UL, 0x000000ffUL }, { 0x00000000UL, 0x00000100UL },
	{ 0xffffffffUL, 0xffffff80UL }, { 0xffffffffUL, 0xffffff7fUL }, { 0x00000000UL, 0x00007fffUL }, { 0x00000000UL, 0x00008000UL },
	{ 0x00000000UL, 0x0000ffffUL }, { 0xffffffffUL, 0xffff8000UL }, { 0x00000000UL, 0x00010000UL }, { 0x00000000UL, 0x7fffffffUL },
	{ 0xffffffffUL, 0x80000000UL }, { 0x00000000UL, 0x80000000UL }, { 0x00000000UL, 0xffffffffUL }, { 0x00000001UL, 0x00000000UL },
	{ 0x7fffffffUL, 0xffffffffUL }, { 0x80000000UL, 0x00000000UL }, { 0x00000000UL, 0x075bcd15UL }, { 0x00200000UL, 0x00000001UL },
	{ 0x00200000UL, 0x20000001UL }, { 0xdeadbeefUL, 0xcafebabeUL }
};

#define SAMPLE_INTEGERS	(sizeof(sample_integers) / sizeof(sample_integers[0]))

/* Makes a double from its two halves. */
static double
double_from_halves(
	uint32_t high,
	uint32_t low)
{
	uint64_t bits;
	double value;

	bits = ((uint64_t)high << 32) | (uint64_t)low;
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* Fills the table of floating operands: signs of zero, ties of rounding, values with a fraction, the edges of 32 bits, huge and tiny values, the infinities and a NaN. */
static void
sample_init(void)
{
	static const double values[SAMPLE_FLOATS - 3] = {
		0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1.5, 2.5, -2.5, 0.1, 3.0, 123456.789, -123456.789, 1e10, 4294967295.0, 2147483648.0,
		-2147483648.0, 16777217.0, 4503599627370497.5, 1e300, 1e-310, 1e38, 3.0e-45, 0.999999
	};
	unsigned number;

	for (number = 0;
	     number < SAMPLE_FLOATS - 3;
	     number++)
		sample_floats[number] = values[number];

	/* The values that the C syntax has no constant for: the infinity and a NaN with a payload. */
	sample_floats[SAMPLE_FLOATS - 3] = double_from_halves(0x7ff00000UL, 0);
	sample_floats[SAMPLE_FLOATS - 2] = double_from_halves(0xfff00000UL, 0);
	sample_floats[SAMPLE_FLOATS - 1] = double_from_halves(0x7ff80000UL, 0x12345UL);
}

/* Returns the operand as the float it is when the width is four bytes, whose range a double sample may exceed. */
static double
sample_operand(
	double value,
	unsigned width)
{
	float single;

	/* A double is as it is. */
	if (width == 8)
		return value;

	/* A value beyond the range of a float is the infinity of its sign, and a NaN stays one. */
	if (value != value)
		return value;

	if (value > 3.0e38)
		return double_from_halves(0x7ff00000UL, 0);

	if (value < -3.0e38)
		return double_from_halves(0xfff00000UL, 0);

	single = (float)value;
	return (double)single;
}

/* Tells whether an operand may be converted to an integer of bits bits: a value that the integer holds after truncation, unsigned or signed. */
static int
convertible(
	double value,
	unsigned bits,
	int is_signed)
{
	double limit;
	unsigned count;

	/* A NaN and an infinity have no integer. */
	if (value != value)
		return 0;

	/* The signed range is half the span below zero and one less above; the unsigned one starts at zero, where anything above -1 truncates to it. */
	limit = 1.0;
	for (count = 0;
	     count < bits - (is_signed != 0);
	     count++)
		limit *= 2.0;

	if (is_signed)
		return value > -limit - 1.0 && value < limit;

	return value > -1.0 && value < limit;
}

/* Makes the integer of a sample, cut to bits bits and extended by its signedness, as a 64-bit value. */
static uint64_t
integer_of_sample(
	const struct sample_integer *sample,
	unsigned bits,
	int is_signed)
{
	uint64_t value;
	uint64_t sign;

	value = ((uint64_t)sample->high << 32) | (uint64_t)sample->low;
	if (bits >= 64)
		return value;

	value &= ((uint64_t)1 << bits) - 1;
	sign = (uint64_t)1 << (bits - 1);
	if (is_signed && (value & sign) != 0)
		value |= ~(((uint64_t)1 << bits) - 1);

	return value;
}

/* The arithmetic C does for the same operation, with the rounding of the width of the type. */
static double
reference_arithmetic(
	const char *name,
	double left,
	double right,
	unsigned width)
{
	volatile float single_left;
	volatile float single_right;
	volatile float single_result;
	volatile double result;

	/* A float does the arithmetic in float. */
	if (width == 4) {
		single_left = (float)left;
		single_right = (float)right;
		if (strcmp(name, "fadd") == 0)
			single_result = single_left + single_right;
		else if (strcmp(name, "fsub") == 0)
			single_result = single_left - single_right;
		else if (strcmp(name, "fmul") == 0)
			single_result = single_left * single_right;
		else
			single_result = single_left / single_right;

		return (double)single_result;
	}

	if (strcmp(name, "fadd") == 0)
		result = left + right;
	else if (strcmp(name, "fsub") == 0)
		result = left - right;
	else if (strcmp(name, "fmul") == 0)
		result = left * right;
	else
		result = left / right;

	return result;
}

/* The comparison C does: the ordered ones are false for a NaN, and "not equal" is true. */
static int
reference_compare(
	const char *name,
	double left,
	double right)
{
	if (strcmp(name, "feq") == 0)
		return left == right;

	if (strcmp(name, "fne") == 0)
		return left != right;

	if (strcmp(name, "flt") == 0)
		return left < right;

	if (strcmp(name, "fle") == 0)
		return left <= right;

	if (strcmp(name, "fgt") == 0)
		return left > right;

	return left >= right;
}

/* Tells whether two doubles are the same value: a NaN is the same as a NaN and the two zeros are not the same. */
static int
same_double(
	double actual,
	double expected)
{
	uint64_t actual_bits;
	uint64_t expected_bits;

	if (actual != actual && expected != expected)
		return 1;

	memcpy(&actual_bits, &actual, 8);
	memcpy(&expected_bits, &expected, 8);
	return actual_bits == expected_bits;
}

/* Puts the words of a floating operand in the argument words: one for a float, two for a double. */
static unsigned
put_float_words(
	uint32_t *words,
	double value,
	unsigned width)
{
	uint64_t bits;
	float single;

	if (width == 4) {
		single = (float)value;
		memcpy(&words[0], &single, 4);
		return 1;
	}

	memcpy(&bits, &value, 8);
	words[0] = (uint32_t)bits;
	words[1] = (uint32_t)(bits >> 32);
	return 2;
}

/* The text of the type of a width: f32 for four bytes, f64 for eight. */
static const char *
float_type_name(
	unsigned width)
{
	if (width == 4)
		return "f32";

	return "f64";
}

/* Makes the IR of one function f for a spec, as text lines in the storage given. */
static void
build_ir(
	const struct sem_spec *spec,
	char text[][96],
	const char *lines[])
{
	const char *type;
	unsigned count;
	unsigned number;

	type = float_type_name(spec->width);
	count = 0;
	switch (spec->kind) {
	case SEM_ARITHMETIC:
		sprintf(text[count++], "func $f global (%s v1, %s v2) -> %s {", type, type, type);
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v3 = %s.%s v1, v2", spec->name, type);
		sprintf(text[count++], "  ret v3");
		break;

	case SEM_NEGATE:
		sprintf(text[count++], "func $f global (%s v1) -> %s {", type, type);
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v2 = fneg.%s v1", type);
		sprintf(text[count++], "  ret v2");
		break;

	case SEM_COMPARE:
		sprintf(text[count++], "func $f global (%s v1, %s v2) -> i32 {", type, type);
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v3 = fcmp.%s.%s v1, v2", spec->name, type);
		sprintf(text[count++], "  ret v3");
		break;

	case SEM_COMPARE_BRANCH:
		sprintf(text[count++], "func $f global (%s v1, %s v2) -> i32 {", type, type);
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v3 = fcmp.%s.%s v1, v2", spec->name, type);
		sprintf(text[count++], "  cbr v3, b1, b2");
		sprintf(text[count++], "b1:");
		sprintf(text[count++], "  ret 1");
		sprintf(text[count++], "b2:");
		sprintf(text[count++], "  ret 0");
		break;

	case SEM_SITOFP:
	case SEM_UITOFP:
		sprintf(text[count++], "func $f global (i%u v1) -> %s {", spec->bits, type);
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v2 = %s.%s.i%u v1", spec->name, type, spec->bits);
		sprintf(text[count++], "  ret v2");
		break;

	case SEM_FPTOSI:
	case SEM_FPTOUI:
		sprintf(text[count++], "func $f global (%s v1) -> i%u {", type, spec->bits);
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v2 = %s.i%u.%s v1", spec->name, spec->bits, type);
		sprintf(text[count++], "  ret v2");
		break;

	case SEM_FPEXT:
		sprintf(text[count++], "func $f global (f32 v1) -> f64 {");
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v2 = fpext.f64.f32 v1");
		sprintf(text[count++], "  ret v2");
		break;

	default:
		sprintf(text[count++], "func $f global (f64 v1) -> f32 {");
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v2 = fptrunc.f32.f64 v1");
		sprintf(text[count++], "  ret v2");
		break;
	}

	sprintf(text[count++], "}");
	for (number = 0;
	     number < count;
	     number++)
		lines[number] = text[number];

	lines[count] = NULL;
}

/* Checks one run: the answer of the machine against the one C gives; label tells which case failed. */
static void
check_run(
	const struct sem_spec *spec,
	const char *level,
	const struct machine *machine,
	double first,
	double second,
	const struct sample_integer *sample,
	const char *label)
{
	double expected_float;
	double actual_float;
	uint64_t expected_integer;
	uint64_t actual_integer;
	uint64_t mask;
	int good;

	/* An instruction the machine does not know, or a stack left full, is a failure of its own. */
	CHECK_U64(machine->failed, 0);
	if (machine->failed) {
		printf("  %s %s at the level %s: the machine failed, operands %g and %g\n", spec->name, label, level, first, second);
		return;
	}

	good = 1;
	switch (spec->kind) {
	case SEM_ARITHMETIC:
	case SEM_NEGATE:
	case SEM_SITOFP:
	case SEM_UITOFP:
	case SEM_FPEXT:
	case SEM_FPTRUNC:
		/* The answer is a float on the stack top. */
		actual_float = (double)machine->stack[0];
		if (spec->kind == SEM_ARITHMETIC)
			expected_float = reference_arithmetic(spec->name, first, second, spec->width);
		else if (spec->kind == SEM_NEGATE)
			expected_float = -first;
		else if (spec->kind == SEM_SITOFP || spec->kind == SEM_UITOFP) {
			expected_integer = integer_of_sample(sample, spec->bits, spec->kind == SEM_SITOFP);
			if (spec->kind == SEM_SITOFP && spec->width == 4)
				expected_float = (double)(float)(int64_t)expected_integer;
			else if (spec->kind == SEM_SITOFP)
				expected_float = (double)(int64_t)expected_integer;
			else if (spec->width == 4)
				expected_float = (double)(float)expected_integer;
			else
				expected_float = (double)expected_integer;
		} else if (spec->kind == SEM_FPEXT)
			expected_float = (double)(float)first;
		else
			expected_float = (double)(float)first;

		good = same_double(actual_float, expected_float);
		CHECK(good);
		if (!good)
			printf("  %s %s at the level %s: operands %.17g and %.17g gave %.17g, C gives %.17g\n", spec->name, label, level, first, second, actual_float, expected_float);
		break;

	case SEM_COMPARE:
	case SEM_COMPARE_BRANCH:
		expected_integer = (uint64_t)reference_compare(spec->name, first, second);
		actual_integer = machine->reg[I386_EAX];
		CHECK_U64(actual_integer, expected_integer);
		if (actual_integer != expected_integer)
			printf("  %s %s at the level %s: operands %.17g and %.17g gave %lu, C gives %lu\n", spec->name, label, level, first, second, (unsigned long)actual_integer, (unsigned long)expected_integer);
		break;

	default:
		/* An integer result: the bits of its width. */
		if (spec->kind == SEM_FPTOSI)
			expected_integer = (uint64_t)(int64_t)first;
		else
			expected_integer = (uint64_t)(uint32_t)first;

		actual_integer = ((uint64_t)machine->reg[I386_EDX] << 32) | (uint64_t)machine->reg[I386_EAX];
		mask = ~(uint64_t)0;
		if (spec->bits < 64)
			mask = ((uint64_t)1 << spec->bits) - 1;

		expected_integer &= mask;
		actual_integer &= mask;
		CHECK_U64(actual_integer, expected_integer);
		if (actual_integer != expected_integer)
			printf("  %s %s at the level %s: operand %.17g gave %lu, C gives %lu\n", spec->name, label, level, first, (unsigned long)actual_integer, (unsigned long)expected_integer);
		break;
	}
}

/* Builds the function of a spec, lowers it, and runs it on every operand that suits it, comparing each answer with C's. */
static void
run_spec(
	const struct sem_spec *spec,
	unsigned features,
	const char *level)
{
	char text[12][96];
	const char *lines[14];
	struct fixture fx;
	struct machine machine;
	uint32_t words[4];
	unsigned word_count;
	unsigned first_number;
	unsigned second_number;
	unsigned integer_number;
	double first;
	double second;
	int is_signed;

	/* Builds and lowers the function. */
	build_ir(spec, text, lines);
	fixture_parse(&fx, lines, features);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (!fx.lowered) {
		fixture_close(&fx);
		return;
	}

	semantic_functions++;

	/* An integer to a float runs on the integers, narrowed to the width and extended by signedness; the upper bits of the argument word are made garbage, which a narrow value must not depend on. */
	if (spec->kind == SEM_SITOFP || spec->kind == SEM_UITOFP) {
		is_signed = (spec->kind == SEM_SITOFP);
		for (integer_number = 0;
		     integer_number < SAMPLE_INTEGERS;
		     integer_number++) {
			if (spec->kind == SEM_UITOFP && spec->bits == 64)
				continue;

			words[0] = (uint32_t)integer_of_sample(&sample_integers[integer_number], spec->bits, is_signed);
			words[1] = (uint32_t)(integer_of_sample(&sample_integers[integer_number], spec->bits, is_signed) >> 32);
			if (spec->bits < 32)
				words[0] = (words[0] & (((uint32_t)1 << spec->bits) - 1)) | (0xdeadbeefUL & ~(((uint32_t)1 << spec->bits) - 1));

			machine_run(&machine, &fx.func, words, spec->bits == 64 ? 2 : 1);
			semantic_runs++;
			check_run(spec, level, &machine, 0, 0, &sample_integers[integer_number], "integer");
		}

		fixture_close(&fx);
		return;
	}

	/* Everything else runs on the floating operands, in pairs for the two-operand operations. */
	for (first_number = 0;
	     first_number < SAMPLE_FLOATS;
	     first_number++) {
		first = sample_operand(sample_floats[first_number], spec->width);
		if (spec->kind == SEM_FPEXT)
			first = sample_operand(sample_floats[first_number], 4);

		if ((spec->kind == SEM_FPTOSI || spec->kind == SEM_FPTOUI) && !convertible(first, spec->bits, spec->kind == SEM_FPTOSI))
			continue;

		/* The operations of one operand run once. */
		if (spec->kind != SEM_ARITHMETIC && spec->kind != SEM_COMPARE && spec->kind != SEM_COMPARE_BRANCH) {
			word_count = put_float_words(words, first, spec->width);
			if (spec->kind == SEM_FPEXT)
				word_count = put_float_words(words, first, 4);

			machine_run(&machine, &fx.func, words, word_count);
			semantic_runs++;
			check_run(spec, level, &machine, first, 0, NULL, "operand");
			continue;
		}

		for (second_number = 0;
		     second_number < SAMPLE_FLOATS;
		     second_number++) {
			second = sample_operand(sample_floats[second_number], spec->width);
			word_count = put_float_words(words, first, spec->width);
			word_count += put_float_words(words + word_count, second, spec->width);
			machine_run(&machine, &fx.func, words, word_count);
			semantic_runs++;
			check_run(spec, level, &machine, first, second, NULL, "pair");
		}
	}

	fixture_close(&fx);
}

/* The CPU levels a case runs at: the name and the features of the module. */
struct sem_level {
	const char *name;
	unsigned features;
};

static const struct sem_level sem_levels[] = {
	{ "386", LEVEL_386 }, { "486", LEVEL_486 }, { "586", LEVEL_586 }, { "686", LEVEL_686 }
};

#define SEM_LEVELS	(sizeof(sem_levels) / sizeof(sem_levels[0]))

/* Runs a table of specs at the 386 and at the 686: the arithmetic and the conversions use no instruction that the level changes, so two levels show it. */
static void
run_specs_at_two_levels(
	const struct sem_spec *specs,
	unsigned count)
{
	unsigned number;

	for (number = 0;
	     number < count;
	     number++) {
		run_spec(&specs[number], LEVEL_386, "386");
		run_spec(&specs[number], LEVEL_686, "686");
	}
}

/* Checks arithmetic semantics: the four operations and the negation on floats and doubles, over the table of operands, against what C computes. */
static void
test_semantic_arithmetic(void)
{
	static const struct sem_spec specs[] = {
		{ SEM_ARITHMETIC, "fadd", 4, 0 }, { SEM_ARITHMETIC, "fsub", 4, 0 }, { SEM_ARITHMETIC, "fmul", 4, 0 }, { SEM_ARITHMETIC, "fdiv", 4, 0 },
		{ SEM_ARITHMETIC, "fadd", 8, 0 }, { SEM_ARITHMETIC, "fsub", 8, 0 }, { SEM_ARITHMETIC, "fmul", 8, 0 }, { SEM_ARITHMETIC, "fdiv", 8, 0 },
		{ SEM_NEGATE, "fneg", 4, 0 }, { SEM_NEGATE, "fneg", 8, 0 }
	};

	run_specs_at_two_levels(specs, sizeof(specs) / sizeof(specs[0]));
}

/* Checks comparison semantics at every CPU level: the six conditions on floats and doubles, as a value and as a branch, over every pair of operands including the unordered ones. */
static void
test_semantic_compare(void)
{
	static const char *const names[6] = { "feq", "fne", "flt", "fle", "fgt", "fge" };
	struct sem_spec spec;
	unsigned name_number;
	unsigned level_number;
	unsigned width;
	int branch;

	for (name_number = 0;
	     name_number < 6;
	     name_number++) {
		for (width = 4;
		     width <= 8;
		     width += 4) {
			for (branch = 0;
			     branch < 2;
			     branch++) {
				spec.kind = SEM_COMPARE;
				if (branch)
					spec.kind = SEM_COMPARE_BRANCH;

				spec.name = names[name_number];
				spec.width = width;
				spec.bits = 0;
				for (level_number = 0;
				     level_number < SEM_LEVELS;
				     level_number++)
					run_spec(&spec, sem_levels[level_number].features, sem_levels[level_number].name);
			}
		}
	}
}

/* Checks conversion semantics: every integer width to a float or a double, a float or a double to every integer width by truncation, and the change of width of a float. */
static void
test_semantic_conversions(void)
{
	static const struct sem_spec specs[] = {
		{ SEM_SITOFP, "sitofp", 4, 8 }, { SEM_SITOFP, "sitofp", 4, 16 }, { SEM_SITOFP, "sitofp", 4, 32 }, { SEM_SITOFP, "sitofp", 4, 64 },
		{ SEM_SITOFP, "sitofp", 8, 8 }, { SEM_SITOFP, "sitofp", 8, 16 }, { SEM_SITOFP, "sitofp", 8, 32 }, { SEM_SITOFP, "sitofp", 8, 64 },
		{ SEM_UITOFP, "uitofp", 4, 8 }, { SEM_UITOFP, "uitofp", 4, 16 }, { SEM_UITOFP, "uitofp", 4, 32 },
		{ SEM_UITOFP, "uitofp", 8, 8 }, { SEM_UITOFP, "uitofp", 8, 16 }, { SEM_UITOFP, "uitofp", 8, 32 },
		{ SEM_FPTOSI, "fptosi", 4, 8 }, { SEM_FPTOSI, "fptosi", 4, 16 }, { SEM_FPTOSI, "fptosi", 4, 32 }, { SEM_FPTOSI, "fptosi", 4, 64 },
		{ SEM_FPTOSI, "fptosi", 8, 8 }, { SEM_FPTOSI, "fptosi", 8, 16 }, { SEM_FPTOSI, "fptosi", 8, 32 }, { SEM_FPTOSI, "fptosi", 8, 64 },
		{ SEM_FPTOUI, "fptoui", 4, 8 }, { SEM_FPTOUI, "fptoui", 4, 16 }, { SEM_FPTOUI, "fptoui", 4, 32 },
		{ SEM_FPTOUI, "fptoui", 8, 8 }, { SEM_FPTOUI, "fptoui", 8, 16 }, { SEM_FPTOUI, "fptoui", 8, 32 },
		{ SEM_FPEXT, "fpext", 4, 0 }, { SEM_FPTRUNC, "fptrunc", 8, 0 }
	};

	run_specs_at_two_levels(specs, sizeof(specs) / sizeof(specs[0]));
}

/* Checks conversion semantics of integer constants: a function with no parameter converts a constant, at every width and signedness, against what C computes. */
static void
test_semantic_constants(void)
{
	static const unsigned widths[3] = { 8, 16, 32 };
	char text[6][96];
	const char *lines[8];
	struct sem_spec spec;
	struct fixture fx;
	struct machine machine;
	unsigned kind_number;
	unsigned bits_number;
	unsigned width;
	unsigned integer_number;
	unsigned bits;
	int is_signed;

	for (kind_number = 0;
	     kind_number < 2;
	     kind_number++) {
		is_signed = (kind_number == 0);
		for (bits_number = 0;
		     bits_number < 4;
		     bits_number++) {
			bits = 64;
			if (bits_number < 3)
				bits = widths[bits_number];

			/* No instruction loads an unsigned 64-bit constant. */
			if (!is_signed && bits == 64)
				continue;

			for (width = 4;
			     width <= 8;
			     width += 4) {
				spec.kind = SEM_UITOFP;
				spec.name = "uitofp";
				if (is_signed) {
					spec.kind = SEM_SITOFP;
					spec.name = "sitofp";
				}

				spec.width = width;
				spec.bits = bits;
				for (integer_number = 0;
				     integer_number < SAMPLE_INTEGERS;
				     integer_number++) {
					sprintf(text[0], "func $f global () -> %s {", float_type_name(width));
					sprintf(text[1], "b0:");
					sprintf(text[2], "  v1 = %s.%s.i%u %ld", spec.name, float_type_name(width), bits, (long)(int64_t)integer_of_sample(&sample_integers[integer_number], bits, 1));
					sprintf(text[3], "  ret v1");
					sprintf(text[4], "}");
					lines[0] = text[0];
					lines[1] = text[1];
					lines[2] = text[2];
					lines[3] = text[3];
					lines[4] = text[4];
					lines[5] = NULL;
					fixture_parse(&fx, lines, LEVEL_686);
					if (fx.parsed)
						fixture_lower(&fx, "f");

					if (fx.lowered) {
						semantic_functions++;
						machine_run(&machine, &fx.func, NULL, 0);
						semantic_runs++;
						check_run(&spec, "686", &machine, 0, 0, &sample_integers[integer_number], "constant");
					}

					fixture_close(&fx);
				}
			}
		}
	}
}

/* Runs the negation of software floating point on the operands: the answer is the operand with its sign bit flipped, in eax for a float and in edx:eax for a double. */
static void
test_semantic_soft_negation(void)
{
	char text[6][96];
	const char *lines[8];
	struct fixture fx;
	struct machine machine;
	uint32_t words[2];
	uint64_t expected;
	uint64_t actual;
	uint64_t bits;
	unsigned width;
	unsigned number;
	unsigned count;
	unsigned word_count;
	double operand;

	for (width = 4;
	     width <= 8;
	     width += 4) {
		count = 0;
		sprintf(text[count++], "func $f global (%s v1) -> %s {", float_type_name(width), float_type_name(width));
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v2 = fneg.%s v1", float_type_name(width));
		sprintf(text[count++], "  ret v2");
		sprintf(text[count++], "}");
		for (number = 0;
		     number < count;
		     number++)
			lines[number] = text[number];

		lines[count] = NULL;
		fixture_parse(&fx, lines, LEVEL_SOFT);
		if (fx.parsed)
			fixture_lower(&fx, "f");

		if (!fx.lowered) {
			fixture_close(&fx);
			continue;
		}

		semantic_functions++;
		for (number = 0;
		     number < SAMPLE_FLOATS;
		     number++) {
			operand = sample_operand(sample_floats[number], width);
			word_count = put_float_words(words, operand, width);
			machine_run(&machine, &fx.func, words, word_count);
			semantic_runs++;
			CHECK_U64(machine.failed, 0);

			/* The bits of the operand with the top bit of the value flipped. */
			if (width == 4) {
				expected = (uint64_t)words[0] ^ 0x80000000UL;
				actual = machine.reg[I386_EAX];
			} else {
				bits = ((uint64_t)words[1] << 32) | (uint64_t)words[0];
				expected = bits ^ ((uint64_t)0x80000000UL << 32);
				actual = ((uint64_t)machine.reg[I386_EDX] << 32) | (uint64_t)machine.reg[I386_EAX];
			}

			CHECK_U64(actual, expected);
		}

		fixture_close(&fx);
	}
}

/* Tells whether a machine function holds an x87 instruction. */
static int
has_x87_instruction(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;

	/* Every instruction of every block. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode >= I386_FLD && inst->opcode <= I386_FLDCW)
				return 1;
		}
	}

	return 0;
}

/* Checks that software floating point makes no x87 instruction: a function with every kind of floating operation is lowered as the code generator does, with the helper calls made first, and its machine code holds none. */
static void
test_soft_float_has_no_x87(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f64 v2, f32 v3, i32 v4) -> f64 {",
		"b0:",
		"  v5 = fadd.f64 v1, v2",
		"  v6 = fneg.f64 v5",
		"  v7 = fcmp.flt.f64 v6, v1",
		"  cbr v7, b1, b2",
		"b1:",
		"  v8 = fpext.f64.f32 v3",
		"  v9 = sitofp.f64.i32 v4",
		"  v10 = fmul.f64 v8, v9",
		"  ret v10",
		"b2:",
		"  v11 = fptosi.i32.f64 v6",
		"  v12 = fptrunc.f32.f64 v6",
		"  v13 = fneg.f32 v12",
		"  v14 = fcmp.fne.f32 v13, v3",
		"  v15 = add.i32 v11, v14",
		"  v16 = uitofp.f64.i32 v15",
		"  ret v16",
		"}",
		NULL
	};
	struct fixture fx;
	int status;

	fixture_parse(&fx, ir, LEVEL_SOFT);
	if (fx.parsed) {
		status = ir_lower_run(&fx.module);
		CHECK_I64(status, 0);
		fixture_lower(&fx, "f");
	}

	if (fx.lowered) {
		CHECK_U64(has_x87_instruction(&fx.func), 0);
		semantic_functions++;
	}

	fixture_close(&fx);

	/* The same function with hardware floating point does use them, which shows that the check can fail. */
	fixture_parse(&fx, ir, LEVEL_686);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered)
		CHECK_U64(has_x87_instruction(&fx.func), 1);

	fixture_close(&fx);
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

	/* Looks at every register operand of the function. */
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
			}
		}
	}

	return count;
}

/* Checks allocation: the compare sequences name eax in the instructions that store the status word and set a byte, and the conversions hold a register across the stores of the control word; the allocator must give every virtual register a place with those uses of eax around.  The allocated function still names frame slots, since the frame is laid out later, so only the allocation and the registers are checked. */
static void
test_allocation(void)
{
	static const char *const compare_ir[] = {
		"func $f global (f64 v1, f64 v2, i32 v3) -> i32 {",
		"b0:",
		"  v4 = fcmp.feq.f64 v1, v2",
		"  v5 = add.i32 v4, v3",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const convert_ir[] = {
		"func $f global (f64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = fptosi.i32.f64 v1",
		"  v4 = add.i32 v3, v2",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const branch_ir[] = {
		"func $f global (f64 v1, f64 v2, i32 v3) -> i32 {",
		"b0:",
		"  v4 = fcmp.fne.f64 v1, v2",
		"  cbr v4, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const *const cases[3] = { compare_ir, convert_ir, branch_ir };
	struct fixture fx;
	unsigned level_number;
	unsigned case_number;
	int status;

	for (case_number = 0;
	     case_number < 3;
	     case_number++) {
		for (level_number = 0;
		     level_number < SEM_LEVELS;
		     level_number++) {
			fixture_parse(&fx, cases[case_number], sem_levels[level_number].features);
			if (fx.parsed)
				fixture_lower(&fx, "f");

			if (fx.lowered) {
				status = cg_allocate(&fx.func, &i386_cg_target_ops, 0, &fx.diag);
				CHECK_I64(status, 0);
				CHECK_U64(count_virtual_registers(&fx.func), 0);
			}

			fixture_close(&fx);
		}
	}
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_arithmetic_text();
	test_refusals();
	test_compare_value_text();
	test_compare_branch_text();
	test_to_float_text();
	test_constant_to_float_text();
	test_to_integer_text();
	test_float_width_text();
	test_soft_negation_text();
	sample_init();
	test_semantic_arithmetic();
	test_semantic_compare();
	test_semantic_conversions();
	test_semantic_constants();
	test_semantic_soft_negation();
	test_soft_float_has_no_x87();
	test_allocation();

	/* The semantic tests must have run the functions they build, on enough inputs. */
	printf("  semantic tests: %lu functions, %lu runs\n", semantic_functions, semantic_runs);
	CHECK(semantic_functions > 150);
	CHECK(semantic_runs > 70000);

	/* Prints the summary line the test runner reads. */
	status = check_report("test_i386_fp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
