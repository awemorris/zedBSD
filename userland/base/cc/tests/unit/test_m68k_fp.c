/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of m68k floating point: the FPU sequences of arithmetic,
 * comparison and conversion, and the negation of software floating point.
 *
 * The first tests are text cases: an IR function is lowered and its machine
 * code is printed one instruction per line as "block: OPCODE operands" and
 * compared with a text written by hand from the selection rules ("vN" is
 * virtual register N, "%name" a physical register, ".N" the width of the
 * access in bytes, "sN" a frame slot, "$N" an immediate).  The semantic
 * tests run the lowered function, and the allocated one, on a small machine
 * that follows the instruction set manual (the floating point registers, the
 * control register and its rounding mode, the condition codes FCMP sets and
 * the predicates that read them, the way FMOVE converts between a memory
 * format and a register) and compare the answer with what C computes for the
 * same operation.
 *
 * Values referenced: [M68KPRM] FMOVE (a single or double memory operand is
 * converted to extended precision on a load and rounded to its width on a
 * store; a byte, word or long data register or immediate is an integer; a
 * store to a data register rounds to an integer by the rounding mode of the
 * control register), FADD, FSUB, FMUL, FDIV, FNEG, FCMP (the condition codes
 * of the destination minus the source, NAN set for a NaN operand), FScc and
 * FBcc (3.6 Table 3-23: the predicates EQ, NE, OGT, OGE, OLT, OLE), the
 * floating point control register (3.5.2 Table 3-21: RND field bits 5-4, 00
 * to nearest, 01 toward zero, 10 toward minus infinity, 11 toward plus
 * infinity); [MC68040UM] 9.7.3.2 (a conversion to an integer of a value that
 * is exactly the smallest integer of the destination is an operand error
 * without the software package).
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
	"FMOVE", "FARITH", "FNEG", "FCMP", "FBCC", "FSCC", "FMOVE_FPCR"
};

/* The names of the physical registers, indexed by the register number of the target. */
static const char *const register_names[M68K_REG_LIMIT] = {
	"?",
	"d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7",
	"a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7",
	"fp0", "fp1", "fp2", "fp3", "fp4", "fp5", "fp6", "fp7",
	"fpcr", "pc"
};

/* The names of the floating point predicates by their number, and "?" for the ones the code generator never uses. */
static const char *const predicate_names[16] = {
	"?", "EQ", "OGT", "OGE", "OLT", "OLE", "?", "?", "?", "?", "?", "?", "?", "?", "NE", "?"
};

/* The names of the operations of FARITH, indexed by the operation. */
static const char *const arith_names[4] = {
	"ADD", "SUB", "MUL", "DIV"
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

	operand = &inst->op[position];

	/* The operation of an arithmetic instruction and the predicate of a branch or a set are names, not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == M68K_FARITH && position == 0) {
		zc_buf_puts(out, arith_names[operand->u.imm & 3]);
		if (operand->size != 4)
			zc_buf_printf(out, ".%u", operand->size);

		return;
	}

	if (operand->kind == CG_OPD_IMM && (inst->opcode == M68K_FBCC || inst->opcode == M68K_FSCC) && position == 0) {
		zc_buf_puts(out, predicate_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == M68K_RTS) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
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

		/* An immediate is a long unless the instruction says otherwise, and then the width is written. */
		if (operand->size != 4)
			zc_buf_printf(out, ".%u", operand->size);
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

	case CG_OPD_BLOCK:
		zc_buf_printf(out, "b%u", (unsigned)operand->u.block);
		break;

	default:
		(void)module;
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

/* The features of the module for each floating point choice: a 68030 with a 68881 or 68882, a 68040, and software floating point. */
#define FEATURES_881	(ZC_FEAT_M68K_881)
#define FEATURES_040	(ZC_FEAT_M68K_040)
#define FEATURES_SOFT	(ZC_FEAT_SOFT_FLOAT)

/* Parses IR text into a fresh module of the m68k target with the given floating point features; the lines end with NULL. */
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
	zc_diag_init(&fx->diag, "test_m68k_fp", fx->log);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_m68k, &fx->diag);
	fx->module.features = (zc_target_m68k.default_features & ~(ZC_FEAT_SOFT_FLOAT | ZC_FEAT_M68K_881 | ZC_FEAT_M68K_040)) | features;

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

/* Lowers a function and compares its machine code with the expected lines; lower runs the lowering of runtime operations first. */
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

/* The text of the type of a width: f32 for four bytes, f64 for eight. */
static const char *
float_type_name(
	unsigned width)
{
	if (width == 4)
		return "f32";

	return "f64";
}

/* The floating point features a case runs with: the name and the features of the module. */
struct sem_features {
	const char *name;
	unsigned features;
};

static const struct sem_features sem_features_list[] = {
	{ "68881", FEATURES_881 }, { "68040", FEATURES_040 }
};

#define SEM_FEATURES	(sizeof(sem_features_list) / sizeof(sem_features_list[0]))

/*
 * The lines of the entry block for the parameters of the text cases, by the shape of the parameter list: a
 * double is copied from the arguments to its slot a word at a time, the low word first; a float is one word.
 */
static const char *const entry_double_double[] = {
	"0: MOVE [%a6+12].4, [s0+4].4",
	"0: MOVE [%a6+8].4, [s0+0].4",
	"0: MOVE [%a6+20].4, [s1+4].4",
	"0: MOVE [%a6+16].4, [s1+0].4",
	"0: BRA b1",
	NULL
};

static const char *const entry_float_float[] = {
	"0: MOVE [%a6+8].4, [s0+0].4",
	"0: MOVE [%a6+12].4, [s1+0].4",
	"0: BRA b1",
	NULL
};

static const char *const entry_float[] = {
	"0: MOVE [%a6+8].4, [s0+0].4",
	"0: BRA b1",
	NULL
};

/* Lowers a function and compares its machine code with the lines of its entry block followed by the lines of its body. */
static void
expect_after_entry(
	const char *name,
	const char *const *ir_lines,
	unsigned features,
	const char *const *entry_lines,
	const char *const *body_lines)
{
	const char *lines[96];
	unsigned count;
	unsigned number;

	/* The entry block is the same for every function with those parameters. */
	count = 0;
	for (number = 0;
	     entry_lines[number] != NULL;
	     number++)
		lines[count++] = entry_lines[number];

	for (number = 0;
	     body_lines[number] != NULL;
	     number++)
		lines[count++] = body_lines[number];

	lines[count] = NULL;
	expect_function_with(name, ir_lines, "f", features, 0, lines);
}

/* Checks the arithmetic and the negation: each loads the left side into fp0, combines it with the right side in memory and stores the result with the width of the type. */
static void
test_arithmetic_text(void)
{
	static const char *const add_neg_ir[] = {
		"func $f global (f64 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = fadd.f64 v1, v2",
		"  v4 = fneg.f64 v3",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const add_neg_body[] = {
		"1: FMOVE [s0+0].8, %fp0.4",
		"1: FARITH ADD, [s1+0].8",
		"1: FMOVE %fp0.4, [s2+0].8",
		"1: FMOVE [s2+0].8, %fp0.4",
		"1: FNEG",
		"1: FMOVE %fp0.4, [s3+0].8",
		"1: FMOVE [s3+0].8, %fp0.4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const single_ir[] = {
		"func $f global (f32 v1, f32 v2) -> f32 {",
		"b0:",
		"  v3 = fsub.f32 v1, v2",
		"  v4 = fmul.f32 v3, v1",
		"  v5 = fdiv.f32 v4, v2",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const single_body[] = {
		"1: FMOVE [s0+0].4, %fp0.4",
		"1: FARITH SUB, [s1+0].4",
		"1: FMOVE %fp0.4, [s2+0].4",
		"1: FMOVE [s2+0].4, %fp0.4",
		"1: FARITH MUL, [s0+0].4",
		"1: FMOVE %fp0.4, [s3+0].4",
		"1: FMOVE [s3+0].4, %fp0.4",
		"1: FARITH DIV, [s1+0].4",
		"1: FMOVE %fp0.4, [s4+0].4",
		"1: FMOVE [s4+0].4, %fp0.4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const negate_ir[] = {
		"func $f global (f32 v1) -> f32 {",
		"b0:",
		"  v2 = fneg.f32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const negate_body[] = {
		"1: FMOVE [s0+0].4, %fp0.4",
		"1: FNEG",
		"1: FMOVE %fp0.4, [s1+0].4",
		"1: FMOVE [s1+0].4, %fp0.4",
		"1: RTS mask=0",
		NULL
	};
	unsigned choice;

	/* The same text for a 68030 with its coprocessor and for a 68040. */
	for (choice = 0;
	     choice < SEM_FEATURES;
	     choice++) {
		expect_after_entry("add and negate, double", add_neg_ir, sem_features_list[choice].features, entry_double_double, add_neg_body);
		expect_after_entry("sub mul div, single", single_ir, sem_features_list[choice].features, entry_float_float, single_body);
		expect_after_entry("negate, single", negate_ir, sem_features_list[choice].features, entry_float, negate_body);
	}
}

/* The comparisons the IR has and the predicate each one is read with: the ordered ones are false for a NaN and "not equal" is true. */
struct compare_case {
	const char *ir_name;
	const char *predicate;
};

static const struct compare_case compare_cases[6] = {
	{ "feq", "EQ" }, { "fne", "NE" }, { "flt", "OLT" }, { "fle", "OLE" }, { "fgt", "OGT" }, { "fge", "OGE" }
};

/* Checks a comparison whose result is a value: the codes are set from the right side and the predicate makes the byte, of which the lowest bit is kept. */
static void
test_compare_value_text(void)
{
	char ir_text[4][96];
	char body_text[6][96];
	const char *ir[6];
	const char *body[8];
	const char *const *entry;
	const char *type;
	unsigned case_number;
	unsigned width;
	unsigned number;

	for (case_number = 0;
	     case_number < 6;
	     case_number++) {
		for (width = 4;
		     width <= 8;
		     width += 4) {
			type = float_type_name(width);
			entry = entry_float_float;
			if (width == 8)
				entry = entry_double_double;

			sprintf(ir_text[0], "func $f global (%s v1, %s v2) -> i32 {", type, type);
			sprintf(ir_text[1], "b0:");
			sprintf(ir_text[2], "  v3 = fcmp.%s.%s v1, v2", compare_cases[case_number].ir_name, type);
			sprintf(ir_text[3], "  ret v3");
			for (number = 0;
			     number < 4;
			     number++)
				ir[number] = ir_text[number];

			ir[4] = "}";
			ir[5] = NULL;

			sprintf(body_text[0], "1: FMOVE [s0+0].%u, %%fp0.4", width);
			sprintf(body_text[1], "1: FCMP [s1+0].%u", width);
			sprintf(body_text[2], "1: FSCC %s, v0.1", compare_cases[case_number].predicate);
			sprintf(body_text[3], "1: AND $1, v0.4");
			sprintf(body_text[4], "1: MOVE v0.4, %%d0.4");
			sprintf(body_text[5], "1: RTS mask=1");
			for (number = 0;
			     number < 6;
			     number++)
				body[number] = body_text[number];

			body[6] = NULL;
			expect_after_entry(compare_cases[case_number].ir_name, ir, FEATURES_881, entry, body);
		}
	}
}

/* Checks a comparison fused with the branch after it: the predicate jumps to the true block and the other block follows; a comparison used twice makes the value and is not fused. */
static void
test_compare_branch_text(void)
{
	static const char *const twice_ir[] = {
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
	static const char *const twice_body[] = {
		"1: FMOVE [s0+0].8, %fp0.4",
		"1: FCMP [s1+0].8",
		"1: FSCC OGT, v0.1",
		"1: AND $1, v0.4",
		"1: TST v0.4",
		"1: BCC $6, b2",
		"1: BRA b3",
		"2: MOVE v0.4, %d0.4",
		"2: RTS mask=1",
		"3: MOVEQ $0, %d0.4",
		"3: RTS mask=1",
		NULL
	};
	char ir_text[8][96];
	char body_text[4][96];
	const char *ir[10];
	const char *body[9];
	const char *const *entry;
	const char *type;
	unsigned case_number;
	unsigned width;
	unsigned number;

	for (case_number = 0;
	     case_number < 6;
	     case_number++) {
		for (width = 4;
		     width <= 8;
		     width += 4) {
			type = float_type_name(width);
			entry = entry_float_float;
			if (width == 8)
				entry = entry_double_double;

			sprintf(ir_text[0], "func $f global (%s v1, %s v2) -> i32 {", type, type);
			sprintf(ir_text[1], "b0:");
			sprintf(ir_text[2], "  v3 = fcmp.%s.%s v1, v2", compare_cases[case_number].ir_name, type);
			sprintf(ir_text[3], "  cbr v3, b1, b2");
			sprintf(ir_text[4], "b1:");
			sprintf(ir_text[5], "  ret 1");
			sprintf(ir_text[6], "b2:");
			sprintf(ir_text[7], "  ret 0");
			for (number = 0;
			     number < 8;
			     number++)
				ir[number] = ir_text[number];

			ir[8] = "}";
			ir[9] = NULL;

			sprintf(body_text[0], "1: FMOVE [s0+0].%u, %%fp0.4", width);
			sprintf(body_text[1], "1: FCMP [s1+0].%u", width);
			sprintf(body_text[2], "1: FBCC %s, b2", compare_cases[case_number].predicate);
			sprintf(body_text[3], "1: BRA b3");
			body[0] = body_text[0];
			body[1] = body_text[1];
			body[2] = body_text[2];
			body[3] = body_text[3];
			body[4] = "2: MOVEQ $1, %d0.4";
			body[5] = "2: RTS mask=1";
			body[6] = "3: MOVEQ $0, %d0.4";
			body[7] = "3: RTS mask=1";
			body[8] = NULL;
			expect_after_entry(compare_cases[case_number].ir_name, ir, FEATURES_040, entry, body);
		}
	}

	expect_after_entry("compare used twice", twice_ir, FEATURES_881, entry_double_double, twice_body);
}

/* Checks the conversions of integers to floats: the integer register is read in the width of its type, which the move extends by its sign, and the result is stored with the width of the float; a constant is extended to a long. */
static void
test_to_float_text(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i16 v2, i8 v3) -> f64 {",
		"b0:",
		"  v4 = sitofp.f64.i32 v1",
		"  v5 = sitofp.f32.i16 v2",
		"  v6 = sitofp.f64.i8 v3",
		"  v7 = sitofp.f32.i32 v1",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: MOVE [%a6+14].2, v1.2",
		"0: MOVE [%a6+19].1, v2.1",
		"0: BRA b1",
		"1: FMOVE v0.4, %fp0.4",
		"1: FMOVE %fp0.4, [s0+0].8",
		"1: FMOVE v1.2, %fp0.4",
		"1: FMOVE %fp0.4, [s1+0].4",
		"1: FMOVE v2.1, %fp0.4",
		"1: FMOVE %fp0.4, [s2+0].8",
		"1: FMOVE v0.4, %fp0.4",
		"1: FMOVE %fp0.4, [s3+0].4",
		"1: FMOVE [s2+0].8, %fp0.4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $f global () -> f64 {",
		"b0:",
		"  v1 = sitofp.f64.i32 -2",
		"  v2 = sitofp.f32.i16 -2",
		"  v3 = sitofp.f64.i8 200",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: BRA b1",
		"1: FMOVE $-2, %fp0.4",
		"1: FMOVE %fp0.4, [s0+0].8",
		"1: FMOVE $-2, %fp0.4",
		"1: FMOVE %fp0.4, [s1+0].4",
		"1: FMOVE $-56, %fp0.4",
		"1: FMOVE %fp0.4, [s2+0].8",
		"1: FMOVE [s0+0].8, %fp0.4",
		"1: RTS mask=0",
		NULL
	};

	expect_function_with("integers to floats", ir, "f", FEATURES_881, 0, expected);
	expect_function_with("constants to floats", constant_ir, "f", FEATURES_040, 0, constant_expected);
}

/* Checks the conversions of floats to integers: the control register is saved and set to round toward zero, a value at most the smallest integer is converted one above it, and the control register is restored; a narrower result is the low part of the long. */
static void
test_to_integer_text(void)
{
	static const char *const double_ir[] = {
		"func $f global (f64 v1, i32 v2) -> f64 {",
		"b0:",
		"  v3 = fptosi.i32.f64 v1",
		"  v4 = sitofp.f64.i32 v3",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: MOVE [%a6+12].4, [s0+4].4",
		"0: MOVE [%a6+8].4, [s0+0].4",
		"0: MOVE [%a6+16].4, v0.4",
		"0: BRA b1",
		"1: FMOVE_FPCR %fpcr.4, v2.4",
		"1: MOVE v2.4, v3.4",
		"1: AND $-49, v3.4",
		"1: OR $16, v3.4",
		"1: FMOVE_FPCR v3.4, %fpcr.4",
		"1: FMOVE [s0+0].8, %fp0.4",
		"1: FCMP $-2147483648",
		"1: FSCC OLE, v4.1",
		"1: AND $1, v4.4",
		"1: FMOVE v4.4, %fp1.4",
		"1: FARITH ADD, %fp1.4",
		"1: FMOVE %fp0.4, v1.4",
		"1: SUB v4.4, v1.4",
		"1: FMOVE_FPCR v2.4, %fpcr.4",
		"1: FMOVE v1.4, %fp0.4",
		"1: FMOVE %fp0.4, [s1+0].8",
		"1: FMOVE [s1+0].8, %fp0.4",
		"1: RTS mask=0",
		NULL
	};
	static const char *const narrow_ir[] = {
		"func $f global (f32 v1) -> i16 {",
		"b0:",
		"  v2 = fptosi.i16.f32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MOVE [%a6+8].4, [s0+0].4",
		"0: BRA b1",
		"1: FMOVE_FPCR %fpcr.4, v1.4",
		"1: MOVE v1.4, v2.4",
		"1: AND $-49, v2.4",
		"1: OR $16, v2.4",
		"1: FMOVE_FPCR v2.4, %fpcr.4",
		"1: FMOVE [s0+0].4, %fp0.4",
		"1: FCMP $-2147483648",
		"1: FSCC OLE, v3.1",
		"1: AND $1, v3.4",
		"1: FMOVE v3.4, %fp1.4",
		"1: FARITH ADD, %fp1.4",
		"1: FMOVE %fp0.4, v0.4",
		"1: SUB v3.4, v0.4",
		"1: FMOVE_FPCR v1.4, %fpcr.4",
		"1: MOVE v0.4, %d0.4",
		"1: RTS mask=1",
		NULL
	};

	expect_function_with("double to integer", double_ir, "f", FEATURES_881, 0, double_expected);
	expect_function_with("single to a half", narrow_ir, "f", FEATURES_040, 0, narrow_expected);
}

/* Checks the change of width of a float: the value is loaded with the width of the source and stored with the width of the result. */
static void
test_float_width_text(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = fpext.f64.f32 v1",
		"  v4 = fptrunc.f32.f64 v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVE [%a6+8].4, [s0+0].4",
		"0: MOVE [%a6+16].4, [s1+4].4",
		"0: MOVE [%a6+12].4, [s1+0].4",
		"0: BRA b1",
		"1: FMOVE [s0+0].4, %fp0.4",
		"1: FMOVE %fp0.4, [s2+0].8",
		"1: FMOVE [s1+0].8, %fp0.4",
		"1: FMOVE %fp0.4, [s3+0].4",
		"1: FMOVE [s2+0].8, %fp0.4",
		"1: RTS mask=0",
		NULL
	};

	expect_function_with("width of a float", ir, "f", FEATURES_881, 0, expected);
}

/* Checks the negation of software floating point: a float is one data register and a double a pair, and the sign is the top bit of the register or of the high one, flipped by an exclusive or; the result is in d0, or d0 and d1. */
static void
test_soft_negation_text(void)
{
	static const char *const single_ir[] = {
		"func $f global (f32 v1) -> f32 {",
		"b0:",
		"  v2 = fneg.f32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const single_expected[] = {
		"0: MOVE [%a6+8].4, v0.4",
		"0: BRA b1",
		"1: MOVE v0.4, v1.4",
		"1: EOR $-2147483648, v1.4",
		"1: MOVE v1.4, %d0.4",
		"1: RTS mask=1",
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
		"0: MOVE [%a6+12].4, v0.4",
		"0: MOVE [%a6+8].4, v1.4",
		"0: BRA b1",
		"1: MOVE v0.4, v2.4",
		"1: MOVE v1.4, v3.4",
		"1: EOR $-2147483648, v3.4",
		"1: MOVE v3.4, %d0.4",
		"1: MOVE v2.4, %d1.4",
		"1: RTS mask=3",
		NULL
	};

	expect_function_with("negate a software float", single_ir, "f", FEATURES_SOFT, 0, single_expected);
	expect_function_with("negate a software double", double_ir, "f", FEATURES_SOFT, 0, double_expected);
}

/* Checks the conversions the FPU does not do, which the lowering of runtime operations makes calls: lowered without it they are refused, with it they are calls. */
static void
test_refusals(void)
{
	static const char *const unsigned_to_float_ir[] = {
		"func $f global (i32 v1) -> f64 {",
		"b0:",
		"  v2 = uitofp.f64.i32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const wide_to_float_ir[] = {
		"func $f global (i64 v1) -> f64 {",
		"b0:",
		"  v2 = sitofp.f64.i64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const float_to_unsigned_ir[] = {
		"func $f global (f64 v1) -> i32 {",
		"b0:",
		"  v2 = fptoui.i32.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const float_to_wide_ir[] = {
		"func $f global (f64 v1) -> i64 {",
		"b0:",
		"  v2 = fptosi.i64.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const calls_ir[] = {
		"func $f global (i32 v1, f64 v2, i64 v3) -> f64 {",
		"b0:",
		"  v4 = uitofp.f64.i32 v1",
		"  v5 = fptoui.i32.f64 v2",
		"  v6 = sitofp.f64.i64 v3",
		"  v7 = fptosi.i64.f64 v2",
		"  ret v4",
		"}",
		NULL
	};
	struct fixture fx;
	struct zc_buf actual;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned calls;
	int status;

	expect_refusal("unsigned to float", unsigned_to_float_ir, "f", FEATURES_881, "lowering of runtime operations");
	expect_refusal("wide to float", wide_to_float_ir, "f", FEATURES_040, "lowering of runtime operations");
	expect_refusal("float to unsigned", float_to_unsigned_ir, "f", FEATURES_881, "lowering of runtime operations");
	expect_refusal("float to wide", float_to_wide_ir, "f", FEATURES_040, "lowering of runtime operations");

	/* With the lowering of runtime operations each of the four is a call, and the function lowers. */
	fixture_parse(&fx, calls_ir, FEATURES_881);
	if (fx.parsed) {
		status = ir_lower_run(&fx.module);
		CHECK_I64(status, 0);
		if (status == 0)
			fixture_lower(&fx, "f");
	}

	if (fx.lowered) {
		calls = 0;
		for (block_number = 0;
		     block_number < cg_block_count(&fx.func);
		     block_number++) {
			block = cg_block_at(&fx.func, block_number);
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode == M68K_JSR)
					calls++;
			}
		}

		CHECK_U64(calls, 4);
		zc_buf_init(&actual);
		print_function(&actual, &fx.module, &fx.func);
		zc_buf_free(&actual);
	}

	fixture_close(&fx);
}



/*
 * A small machine that runs the MIR of a lowered function, before or after register allocation.
 *
 * Its instructions follow the instruction set manual, not the selection: the moves and the logic operations
 * of the integer unit that the floating point sequences use (a byte written to a data register keeps the
 * rest of the register), and the floating point unit: the registers hold double precision values, a load of a
 * single or double memory operand or of an integer converts exactly, a store rounds to the width of its
 * operand, a store to a data register rounds by the mode of the control register, FCMP sets the negative, zero and
 * NaN codes of the destination minus the source, and the predicates read them as Table 3-23 says.  The memory
 * is big endian.  The registers start with unrelated values, so a sequence that reads a register it never
 * wrote, or relies on the upper bits of a narrow value, gives a different answer on each run.
 *
 * The registers of the unit are held as doubles: the extended precision of the real unit is wider, so a
 * result of one instruction is exact whenever the double is, and the cases that would round twice (a double
 * result of a sum of extended values) are not made by these sequences, which load every operand from memory.
 */

/* How many functions and how many runs of them the semantic tests have made; main reports them and checks that they ran. */
static unsigned long semantic_functions;
static unsigned long semantic_runs;

/* The size of the machine's memory and where its parts are: arguments above the frame pointer, frame slots. */
#define MACHINE_MEMORY		0x10000U
#define MACHINE_FRAME		0x8000U
#define MACHINE_STACK		0x7800U
#define MACHINE_SLOTS		0x4000U
#define MACHINE_SLOT_SIZE	0x100U
#define MACHINE_REGISTERS	4096U

/* The rounding mode field of the control register, bits 5 and 4, and its values. */
#define FPCR_ROUND_SHIFT	4U
#define FPCR_ROUND_NEAREST	0U
#define FPCR_ROUND_ZERO		1U
#define FPCR_ROUND_MINUS	2U
#define FPCR_ROUND_PLUS		3U

/* The state of the machine: registers by register number (physical and virtual), the flags, the floating point unit, the memory and the function being run. */
struct machine {
	uint32_t reg[MACHINE_REGISTERS];
	unsigned x;
	unsigned n;
	unsigned z;
	unsigned v;
	unsigned c;
	double fp[8];
	uint32_t fpcr;
	unsigned fp_n;
	unsigned fp_z;
	unsigned fp_nan;
	unsigned char memory[MACHINE_MEMORY];
	const struct cg_func *func;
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

/* Tells whether a register is a floating point data register fp0 to fp7. */
static int
machine_is_float_register(
	cg_reg reg)
{
	/* The eight registers are consecutive. */
	return reg >= M68K_FP0 && reg <= M68K_FP7;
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

/* Returns the byte address of the memory operand of an instruction: a frame slot or a base register and the displacement. */
static uint32_t
machine_address(
	struct machine *machine,
	const struct cg_operand *operand)
{
	uint32_t address;

	/* A frame slot or a base register is where the address starts. */
	address = 0;
	if (operand->u.mem.slot >= 0)
		address = MACHINE_SLOTS + MACHINE_SLOT_SIZE * (uint32_t)operand->u.mem.slot;
	else if (operand->u.mem.base != CG_REG_NONE)
		address = machine->reg[operand->u.mem.base];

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

/* Reads one operand as an unsigned value of size bytes. */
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

/* Does one addition or subtraction at a width, and sets N, Z, V, C as the manual says. */
static uint32_t
machine_add_sub(
	struct machine *machine,
	int subtract,
	uint32_t left,
	uint32_t right,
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
		wide = (uint64_t)left - (uint64_t)right;
		result = (uint32_t)wide & mask;
		machine->c = (uint64_t)left < (uint64_t)right;
		machine->v = (((left ^ right) & (left ^ result)) & sign) != 0;
	} else {
		wide = (uint64_t)left + (uint64_t)right;
		result = (uint32_t)wide & mask;
		machine->c = (wide >> (size * 8)) & 1U;
		machine->v = (((left ^ result) & (right ^ result)) & sign) != 0;
	}

	machine->n = (result & sign) != 0;
	machine->z = result == 0;
	machine->x = machine->c;

	/* Succeeded: the result in the width. */
	return result;
}

/* Reads the value of a floating point source operand: a single or double memory operand, an integer register or immediate, or a floating point register. */
static double
machine_float_source(
	struct machine *machine,
	const struct cg_operand *operand)
{
	uint32_t address;
	uint32_t high;
	uint32_t low;
	uint32_t word;
	uint64_t bits;
	float single;
	double value;
	unsigned size;

	/* A floating point register is its value. */
	if (operand->kind == CG_OPD_REG && machine_is_float_register(operand->u.reg))
		return machine->fp[operand->u.reg - M68K_FP0];

	/* A data register or an immediate is an integer of the width of the operand, extended by its sign. */
	if (operand->kind == CG_OPD_REG || operand->kind == CG_OPD_IMM) {
		size = operand->size;
		if (size != 1 && size != 2 && size != 4) {
			machine->failed = 1;
			return 0.0;
		}

		word = machine_read(machine, operand, size);
		if ((word & machine_sign(size)) != 0)
			word |= ~machine_mask(size);

		return (double)(int32_t)word;
	}

	/* Memory is a single of four bytes or a double of eight, whose first word is the high one. */
	if (operand->kind != CG_OPD_MEM || (operand->size != 4 && operand->size != 8)) {
		machine->failed = 1;
		return 0.0;
	}

	address = machine_address(machine, operand);
	if (operand->size == 4) {
		word = machine_read_memory(machine, address, 4);
		memcpy(&single, &word, 4);
		return (double)single;
	}

	high = machine_read_memory(machine, address, 4);
	low = machine_read_memory(machine, address + 4, 4);
	bits = ((uint64_t)high << 32) | (uint64_t)low;
	memcpy(&value, &bits, 8);
	return value;
}

/* Rounds a value to an integer by the mode of the control register; returns 0 when the value has no integer in 32 bits, or is exactly the smallest one, which the 68040 refuses. */
static int
machine_round_to_integer(
	const struct machine *machine,
	double value,
	int32_t *result)
{
	int64_t whole;
	double fraction;
	unsigned mode;

	/* A NaN and a value beyond the range have no integer; the smallest 32-bit integer is an operand error of the 68040. */
	if (value != value || value <= -2147483649.0 || value >= 2147483649.0)
		return 0;

	/* The part toward zero, and what is left over. */
	whole = (int64_t)value;
	fraction = value - (double)whole;
	mode = (machine->fpcr >> FPCR_ROUND_SHIFT) & 3U;

	/* Rounds by the mode: toward zero keeps the whole part; the others look at the fraction. */
	if (mode == FPCR_ROUND_MINUS) {
		if (fraction < 0.0)
			whole--;
	} else if (mode == FPCR_ROUND_PLUS) {
		if (fraction > 0.0)
			whole++;
	} else if (mode == FPCR_ROUND_NEAREST) {
		if (fraction > 0.5 || (fraction == 0.5 && (whole & 1) != 0))
			whole++;
		else if (fraction < -0.5 || (fraction == -0.5 && (whole & 1) != 0))
			whole--;
	}

	/* The result must fit, and the smallest integer exactly is the operand error. */
	if (whole < -2147483647L || whole > 2147483647L)
		return 0;

	*result = (int32_t)whole;
	return 1;
}

/* Stores a floating point register to its destination: a single or double memory operand rounds to its width, a data register takes an integer. */
static void
machine_float_store(
	struct machine *machine,
	const struct cg_operand *operand,
	double value)
{
	uint32_t address;
	uint32_t word;
	uint64_t bits;
	float single;
	int32_t integer;

	/* A data register takes a 32-bit integer rounded by the control register's mode. */
	if (operand->kind == CG_OPD_REG) {
		if (operand->size != 4 || !machine_round_to_integer(machine, value, &integer)) {
			machine->failed = 1;
			return;
		}

		machine_write(machine, operand, 4, (uint32_t)integer);
		return;
	}

	/* Memory is a single of four bytes or a double of eight. */
	if (operand->kind != CG_OPD_MEM || (operand->size != 4 && operand->size != 8)) {
		machine->failed = 1;
		return;
	}

	address = machine_address(machine, operand);
	if (operand->size == 4) {
		single = (float)value;
		memcpy(&word, &single, 4);
		machine_write_memory(machine, address, 4, word);
		return;
	}

	memcpy(&bits, &value, 8);
	machine_write_memory(machine, address, 4, (uint32_t)(bits >> 32));
	machine_write_memory(machine, address + 4, 4, (uint32_t)bits);
}

/* Sets the floating point condition codes of the destination minus the source: the negative and zero codes, and NAN for an operand that is a NaN. */
static void
machine_float_compare(
	struct machine *machine,
	double destination,
	double source)
{
	/* An unordered pair sets NAN and nothing else the predicates read. */
	if (destination != destination || source != source) {
		machine->fp_nan = 1;
		machine->fp_z = 0;
		machine->fp_n = 0;
		return;
	}

	machine->fp_nan = 0;
	machine->fp_z = destination == source;
	machine->fp_n = destination < source;
}

/* Tells whether a floating point predicate holds for the condition codes; -1 for a predicate the machine does not know. */
static int
machine_predicate(
	const struct machine *machine,
	unsigned predicate)
{
	/* Each predicate reads the codes as Table 3-23 says. */
	switch (predicate) {
	case M68K_FCC_EQ:
		return machine->fp_z != 0;

	case M68K_FCC_NE:
		return machine->fp_z == 0;

	case M68K_FCC_OGT:
		return !(machine->fp_nan || machine->fp_z || machine->fp_n);

	case M68K_FCC_OGE:
		return machine->fp_z || !(machine->fp_nan || machine->fp_n);

	case M68K_FCC_OLT:
		return machine->fp_n && !(machine->fp_nan || machine->fp_z);

	case M68K_FCC_OLE:
		return machine->fp_z || (machine->fp_n && !machine->fp_nan);

	default:
		return -1;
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
	uint32_t left;
	uint32_t right;
	uint32_t result;
	unsigned size;
	int condition;
	double value;
	double source;

	*jumped = 0;
	size = 4;
	if (inst->operand_count >= 2)
		size = inst->op[1].size;

	/* Runs the instruction by its opcode. */
	switch (inst->opcode) {
	case M68K_MOVE:
		/* A move of a width: N and Z from the value, V and C cleared, X untouched. */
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

	case M68K_ADD:
	case M68K_SUB:
		right = machine_read(machine, &inst->op[0], size);
		left = machine_read(machine, &inst->op[1], size);
		result = machine_add_sub(machine, inst->opcode == M68K_SUB, left, right, size);
		machine_write(machine, &inst->op[1], size, result);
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

	case M68K_BRA:
		*next_block = inst->op[0].u.block;
		*jumped = 1;
		break;

	case M68K_RTS:
		return 0;

	case M68K_FMOVE:
		/* A floating point register is loaded from a memory operand, an integer or a register, or stored to memory or a data register. */
		if (inst->op[1].kind == CG_OPD_REG && machine_is_float_register(inst->op[1].u.reg)) {
			value = machine_float_source(machine, &inst->op[0]);
			machine->fp[inst->op[1].u.reg - M68K_FP0] = value;
		} else if (inst->op[0].kind == CG_OPD_REG && machine_is_float_register(inst->op[0].u.reg)) {
			machine_float_store(machine, &inst->op[1], machine->fp[inst->op[0].u.reg - M68K_FP0]);
		} else {
			machine->failed = 1;
		}
		break;

	case M68K_FARITH:
		/* fp0 = fp0 op source; the operation is the first operand. */
		source = machine_float_source(machine, &inst->op[1]);
		value = machine->fp[0];
		switch (inst->op[0].u.imm) {
		case M68K_FARITH_ADD:
			value = value + source;
			break;

		case M68K_FARITH_SUB:
			value = value - source;
			break;

		case M68K_FARITH_MUL:
			value = value * source;
			break;

		case M68K_FARITH_DIV:
			value = value / source;
			break;

		default:
			machine->failed = 1;
			break;
		}

		machine->fp[0] = value;
		break;

	case M68K_FNEG:
		machine->fp[0] = -machine->fp[0];
		break;

	case M68K_FCMP:
		source = machine_float_source(machine, &inst->op[0]);
		machine_float_compare(machine, machine->fp[0], source);
		break;

	case M68K_FSCC:
		/* The byte is all ones when the predicate holds and zero otherwise; no flag changes. */
		condition = machine_predicate(machine, (unsigned)inst->op[0].u.imm);
		if (condition < 0)
			machine->failed = 1;

		result = 0;
		if (condition > 0)
			result = 0xffU;

		machine_write(machine, &inst->op[1], 1, result);
		break;

	case M68K_FBCC:
		condition = machine_predicate(machine, (unsigned)inst->op[0].u.imm);
		if (condition < 0)
			machine->failed = 1;

		if (condition > 0) {
			*next_block = inst->op[1].u.block;
			*jumped = 1;
		}
		break;

	case M68K_FMOVE_FPCR:
		/* The control register is read into a data register or written from one; nothing else moves it. */
		if (inst->op[0].kind == CG_OPD_REG && inst->op[0].u.reg == M68K_FPCR) {
			machine_write(machine, &inst->op[1], 4, machine->fpcr);
		} else if (inst->op[1].kind == CG_OPD_REG && inst->op[1].u.reg == M68K_FPCR) {
			machine->fpcr = machine_read(machine, &inst->op[0], 4);
		} else {
			machine->failed = 1;
		}
		break;

	default:
		machine->failed = 1;
		break;
	}

	/* Succeeded: the next instruction. */
	return 1;
}

/* Runs a function on the argument words (the first word at the lowest address) with the control register fpcr, and sets the failure when the code misbehaves. */
static void
machine_run(
	struct machine *machine,
	const struct cg_func *func,
	const uint32_t *words,
	unsigned word_count,
	uint32_t fpcr)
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
	machine->state = ((uint64_t)0x9e3779b9UL << 32) | (uint64_t)0x7f4a7c15UL;
	for (number = 0;
	     number < MACHINE_REGISTERS;
	     number++)
		machine->reg[number] = machine_random(machine);

	for (number = 0;
	     number < 8;
	     number++)
		machine->fp[number] = (double)(int32_t)machine_random(machine) / 7.0;

	machine->x = machine_random(machine) & 1U;
	machine->n = machine_random(machine) & 1U;
	machine->z = machine_random(machine) & 1U;
	machine->v = machine_random(machine) & 1U;
	machine->c = machine_random(machine) & 1U;
	machine->fp_n = machine_random(machine) & 1U;
	machine->fp_z = machine_random(machine) & 1U;
	machine->fp_nan = machine_random(machine) & 1U;
	machine->fpcr = fpcr;
	machine->func = func;

	/* The frame pointer and the stack pointer, and the arguments above the return address. */
	machine->reg[M68K_A6] = MACHINE_FRAME;
	machine->reg[M68K_A7] = MACHINE_STACK;
	for (number = 0;
	     number < word_count;
	     number++)
		machine_write_memory(machine, MACHINE_FRAME + 8 + 4 * number, 4, words[number]);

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
}

/* The kinds of function the semantic tests build. */
enum sem_kind {
	SEM_ARITHMETIC,
	SEM_NEGATE,
	SEM_COMPARE,
	SEM_COMPARE_BRANCH,
	SEM_SITOFP,
	SEM_FPTOSI,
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
#define SAMPLE_FLOATS	37U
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
	{ 0x7fffffffUL, 0xffffffffUL }, { 0x80000000UL, 0x00000000UL }, { 0x00000000UL, 0x075bcd15UL }, { 0x00000000UL, 0x01000001UL },
	{ 0xffffffffUL, 0xfeffffffUL }, { 0xdeadbeefUL, 0xcafebabeUL }
};

#define SAMPLE_INTEGERS	(sizeof(sample_integers) / sizeof(sample_integers[0]))

/* The control register values the conversions run with: each rounding mode, and bits set in the other fields, which must come back as they were. */
static const uint32_t sample_controls[5] = {
	0x00000000UL, 0x00000010UL, 0x00000020UL, 0x00000030UL, 0x00004080UL
};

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

/* Fills the table of floating operands: signs of zero, ties of rounding, values with a fraction, the edges of 32 bits (including the values just below the smallest 32-bit integer, which truncate to it), huge and tiny values, the infinities and a NaN. */
static void
sample_init(void)
{
	static const double values[SAMPLE_FLOATS - 3] = {
		0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1.5, 2.5, -2.5, 0.1, 3.0, 123456.789, -123456.789, 1e10, 4294967295.0, 2147483648.0,
		-2147483648.0, 16777217.0, 4503599627370497.5, 1e300, 1e-310, 1e38, 3.0e-45, 0.999999, -0.999999,
		-2147483648.5, -2147483648.9999, -2147483647.5, 2147483647.5, 2147483647.0, -2147483647.0, 65535.5, -32768.5, -129.5
	};
	unsigned number;

	for (number = 0;
	     number < SAMPLE_FLOATS - 3;
	     number++)
		sample_floats[number] = values[number];

	/* The values that the C syntax has no constant for: the infinities and a NaN with a payload. */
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

/* Tells whether an operand may be converted to a signed integer of bits bits: a value that the integer holds after truncation. */
static int
convertible(
	double value,
	unsigned bits)
{
	double limit;
	unsigned count;

	/* A NaN has no integer. */
	if (value != value)
		return 0;

	/* The range is half the span below zero and one less above; a value above -(limit + 1) truncates into it. */
	limit = 1.0;
	for (count = 0;
	     count < bits - 1;
	     count++)
		limit *= 2.0;

	return value > -limit - 1.0 && value < limit;
}

/* Makes the integer of a sample, cut to bits bits and extended by its sign, as a 64-bit value. */
static uint64_t
integer_of_sample(
	const struct sample_integer *sample,
	unsigned bits)
{
	uint64_t value;
	uint64_t sign;

	value = ((uint64_t)sample->high << 32) | (uint64_t)sample->low;
	if (bits >= 64)
		return value;

	value &= ((uint64_t)1 << bits) - 1;
	sign = (uint64_t)1 << (bits - 1);
	if ((value & sign) != 0)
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

/* Puts the words of a floating operand in the argument words: one for a float, two for a double whose first word is the high one. */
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
	words[0] = (uint32_t)(bits >> 32);
	words[1] = (uint32_t)bits;
	return 2;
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
		sprintf(text[count++], "func $f global (i%u v1) -> %s {", spec->bits, type);
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v2 = sitofp.%s.i%u v1", type, spec->bits);
		sprintf(text[count++], "  ret v2");
		break;

	case SEM_FPTOSI:
		sprintf(text[count++], "func $f global (%s v1) -> i%u {", type, spec->bits);
		sprintf(text[count++], "b0:");
		sprintf(text[count++], "  v2 = fptosi.i%u.%s v1", spec->bits, type);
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

/* Checks one run: the answer of the machine against the one C gives; label tells which case failed, control the control register the run started with. */
static void
check_run(
	const struct sem_spec *spec,
	const char *features,
	const struct machine *machine,
	uint32_t control,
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

	/* An instruction the machine does not know, or a trap, is a failure of its own. */
	CHECK_U64(machine->failed, 0);
	if (machine->failed) {
		printf("  %s %s with %s: the machine failed, operands %.17g and %.17g, control %lx\n", spec->name, label, features, first, second, (unsigned long)control);
		return;
	}

	/* The function must leave the control register as it found it. */
	CHECK_U64(machine->fpcr, control);
	if (machine->fpcr != control)
		printf("  %s %s with %s: the control register is %lx, was %lx\n", spec->name, label, features, (unsigned long)machine->fpcr, (unsigned long)control);

	good = 1;
	switch (spec->kind) {
	case SEM_ARITHMETIC:
	case SEM_NEGATE:
	case SEM_SITOFP:
	case SEM_FPEXT:
	case SEM_FPTRUNC:
		/* The answer is a float in fp0. */
		actual_float = machine->fp[0];
		if (spec->kind == SEM_ARITHMETIC) {
			expected_float = reference_arithmetic(spec->name, first, second, spec->width);
		} else if (spec->kind == SEM_NEGATE) {
			expected_float = -first;
		} else if (spec->kind == SEM_SITOFP) {
			expected_integer = integer_of_sample(sample, spec->bits);
			if (spec->width == 4)
				expected_float = (double)(float)(int64_t)expected_integer;
			else
				expected_float = (double)(int64_t)expected_integer;
		} else {
			expected_float = (double)(float)first;
		}

		good = same_double(actual_float, expected_float);
		CHECK(good);
		if (!good)
			printf("  %s %s with %s: operands %.17g and %.17g gave %.17g, C gives %.17g\n", spec->name, label, features, first, second, actual_float, expected_float);
		break;

	case SEM_COMPARE:
	case SEM_COMPARE_BRANCH:
		expected_integer = (uint64_t)reference_compare(spec->name, first, second);
		actual_integer = machine->reg[M68K_D0];
		CHECK_U64(actual_integer, expected_integer);
		if (actual_integer != expected_integer)
			printf("  %s %s with %s: operands %.17g and %.17g gave %lu, C gives %lu\n", spec->name, label, features, first, second, (unsigned long)actual_integer, (unsigned long)expected_integer);
		break;

	default:
		/* An integer result: the bits of its width. */
		expected_integer = (uint64_t)(int64_t)first;
		actual_integer = machine->reg[M68K_D0];
		mask = ((uint64_t)1 << spec->bits) - 1;
		if (spec->bits >= 32)
			mask = 0xffffffffUL;

		expected_integer &= mask;
		actual_integer &= mask;
		CHECK_U64(actual_integer, expected_integer);
		if (actual_integer != expected_integer)
			printf("  %s %s with %s: operand %.17g gave %lu, C gives %lu, control %lx\n", spec->name, label, features, first, (unsigned long)actual_integer, (unsigned long)expected_integer, (unsigned long)control);
		break;
	}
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

	/* Looks at every register operand and every base of the function. */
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
			}
		}
	}

	/* Succeeded: how many. */
	return count;
}

/*
 * Allocates the registers of a lowered function and checks the result, so that the machine can run the
 * allocated form: 1 when it worked.  A function with hardware floating point keeps its frame slots, which
 * the frame layout of the emit stage replaces, so only a function without slots is verified as laid out.
 */
static int
fixture_allocate(
	struct fixture *fx,
	int has_slots)
{
	int status;

	status = cg_allocate(&fx->func, &m68k_cg_target_ops, 0, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(fx->log);
		return 0;
	}

	CHECK_U64(count_virtual_registers(&fx->func), 0);
	if (has_slots)
		return 1;

	status = cg_verify(&fx->func, &m68k_cg_target_ops, 1, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(fx->log);
		return 0;
	}

	return 1;
}

/* Runs a spec's function on every operand that suits it, in the form the fixture holds (lowered or allocated), comparing each answer with C's. */
static void
run_operands(
	const struct sem_spec *spec,
	struct fixture *fx,
	const char *features,
	const char *form)
{
	struct machine *machine;
	uint32_t words[4];
	unsigned word_count;
	unsigned first_number;
	unsigned second_number;
	unsigned integer_number;
	unsigned control_number;
	uint32_t control;
	double first;
	double second;
	char label[32];

	machine = malloc(sizeof(*machine));
	CHECK(machine != NULL);
	if (machine == NULL)
		return;

	sprintf(label, "%s", form);

	/* An integer to a float runs on the integers, narrowed to the width; the upper bits of the argument word are made garbage, which a narrow value must not depend on. */
	if (spec->kind == SEM_SITOFP) {
		for (integer_number = 0;
		     integer_number < SAMPLE_INTEGERS;
		     integer_number++) {
			words[0] = (uint32_t)integer_of_sample(&sample_integers[integer_number], spec->bits);
			if (spec->bits < 32)
				words[0] = (words[0] & (((uint32_t)1 << spec->bits) - 1)) | (0xdeadbeefUL & ~(((uint32_t)1 << spec->bits) - 1));

			machine_run(machine, &fx->func, words, 1, 0);
			semantic_runs++;
			check_run(spec, features, machine, 0, 0, 0, &sample_integers[integer_number], label);
		}

		free(machine);
		return;
	}

	/* Everything else runs on the floating operands, in pairs for the two-operand operations. */
	for (first_number = 0;
	     first_number < SAMPLE_FLOATS;
	     first_number++) {
		first = sample_operand(sample_floats[first_number], spec->width);
		if (spec->kind == SEM_FPEXT)
			first = sample_operand(sample_floats[first_number], 4);

		if (spec->kind == SEM_FPTOSI && !convertible(first, spec->bits))
			continue;

		/* The operations of one operand run once; a conversion to an integer runs with each control register value. */
		if (spec->kind != SEM_ARITHMETIC && spec->kind != SEM_COMPARE && spec->kind != SEM_COMPARE_BRANCH) {
			word_count = put_float_words(words, first, spec->width);
			if (spec->kind == SEM_FPEXT)
				word_count = put_float_words(words, first, 4);

			for (control_number = 0;
			     control_number < 5;
			     control_number++) {
				control = sample_controls[control_number];
				machine_run(machine, &fx->func, words, word_count, control);
				semantic_runs++;
				check_run(spec, features, machine, control, first, 0, NULL, label);
				if (spec->kind != SEM_FPTOSI)
					break;
			}

			continue;
		}

		for (second_number = 0;
		     second_number < SAMPLE_FLOATS;
		     second_number++) {
			second = sample_operand(sample_floats[second_number], spec->width);
			word_count = put_float_words(words, first, spec->width);
			word_count += put_float_words(words + word_count, second, spec->width);
			machine_run(machine, &fx->func, words, word_count, 0);
			semantic_runs++;
			check_run(spec, features, machine, 0, first, second, NULL, label);
		}
	}

	free(machine);
}

/* Builds the function of a spec, lowers it, and runs it lowered and allocated. */
static void
run_spec(
	const struct sem_spec *spec,
	unsigned features,
	const char *features_name)
{
	char text[12][96];
	const char *lines[14];
	struct fixture fx;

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

	/* The lowered form with virtual registers first, then the form after allocation. */
	run_operands(spec, &fx, features_name, "lowered");
	if (fixture_allocate(&fx, 1))
		run_operands(spec, &fx, features_name, "allocated");

	fixture_close(&fx);
}

/* Runs each spec with both floating point choices. */
static void
run_specs_with_both(
	const struct sem_spec *specs,
	unsigned count)
{
	unsigned number;
	unsigned choice;

	for (number = 0;
	     number < count;
	     number++) {
		for (choice = 0;
		     choice < SEM_FEATURES;
		     choice++)
			run_spec(&specs[number], sem_features_list[choice].features, sem_features_list[choice].name);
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

	run_specs_with_both(specs, sizeof(specs) / sizeof(specs[0]));
}

/* Checks comparison semantics: the six conditions on floats and doubles, as a value and as a branch, over every pair of operands including the unordered ones. */
static void
test_semantic_compare(void)
{
	static const char *const names[6] = { "feq", "fne", "flt", "fle", "fgt", "fge" };
	struct sem_spec spec;
	unsigned name_number;
	unsigned choice;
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
				for (choice = 0;
				     choice < SEM_FEATURES;
				     choice++)
					run_spec(&spec, sem_features_list[choice].features, sem_features_list[choice].name);
			}
		}
	}
}

/* Checks conversion semantics: every signed integer width to a float or a double, a float or a double to every signed integer width of up to 32 bits by truncation under each rounding mode, and the change of width of a float. */
static void
test_semantic_conversions(void)
{
	static const struct sem_spec specs[] = {
		{ SEM_SITOFP, "sitofp", 4, 8 }, { SEM_SITOFP, "sitofp", 4, 16 }, { SEM_SITOFP, "sitofp", 4, 32 },
		{ SEM_SITOFP, "sitofp", 8, 8 }, { SEM_SITOFP, "sitofp", 8, 16 }, { SEM_SITOFP, "sitofp", 8, 32 },
		{ SEM_FPTOSI, "fptosi", 4, 8 }, { SEM_FPTOSI, "fptosi", 4, 16 }, { SEM_FPTOSI, "fptosi", 4, 32 },
		{ SEM_FPTOSI, "fptosi", 8, 8 }, { SEM_FPTOSI, "fptosi", 8, 16 }, { SEM_FPTOSI, "fptosi", 8, 32 },
		{ SEM_FPEXT, "fpext", 4, 0 }, { SEM_FPTRUNC, "fptrunc", 8, 0 }
	};

	run_specs_with_both(specs, sizeof(specs) / sizeof(specs[0]));
}

/* Checks conversion semantics of integer constants: a function with no parameter converts a constant, at every width, against what C computes. */
static void
test_semantic_constants(void)
{
	static const unsigned widths[3] = { 8, 16, 32 };
	char text[6][96];
	const char *lines[8];
	struct sem_spec spec;
	struct fixture fx;
	struct machine *machine;
	unsigned bits_number;
	unsigned width;
	unsigned integer_number;
	unsigned bits;

	machine = malloc(sizeof(*machine));
	CHECK(machine != NULL);
	if (machine == NULL)
		return;

	for (bits_number = 0;
	     bits_number < 3;
	     bits_number++) {
		bits = widths[bits_number];
		for (width = 4;
		     width <= 8;
		     width += 4) {
			spec.kind = SEM_SITOFP;
			spec.name = "sitofp";
			spec.width = width;
			spec.bits = bits;
			for (integer_number = 0;
			     integer_number < SAMPLE_INTEGERS;
			     integer_number++) {
				sprintf(text[0], "func $f global () -> %s {", float_type_name(width));
				sprintf(text[1], "b0:");
				sprintf(text[2], "  v1 = sitofp.%s.i%u %ld", float_type_name(width), bits, (long)(int64_t)integer_of_sample(&sample_integers[integer_number], bits));
				sprintf(text[3], "  ret v1");
				sprintf(text[4], "}");
				lines[0] = text[0];
				lines[1] = text[1];
				lines[2] = text[2];
				lines[3] = text[3];
				lines[4] = text[4];
				lines[5] = NULL;
				fixture_parse(&fx, lines, FEATURES_040);
				if (fx.parsed)
					fixture_lower(&fx, "f");

				if (fx.lowered) {
					semantic_functions++;
					machine_run(machine, &fx.func, NULL, 0, 0);
					semantic_runs++;
					check_run(&spec, "68040", machine, 0, 0, 0, &sample_integers[integer_number], "constant");
				}

				fixture_close(&fx);
			}
		}
	}

	free(machine);
}

/* Runs the negation of software floating point on the operands: the answer is the operand with its sign bit flipped, in d0 for a float and in d0:d1 for a double, in both the lowered and the allocated form. */
static void
test_semantic_soft_negation(void)
{
	char text[6][96];
	const char *lines[8];
	struct fixture fx;
	struct machine *machine;
	uint32_t words[2];
	uint64_t expected;
	uint64_t actual;
	uint64_t bits;
	unsigned width;
	unsigned number;
	unsigned count;
	unsigned word_count;
	unsigned form;
	double operand;

	machine = malloc(sizeof(*machine));
	CHECK(machine != NULL);
	if (machine == NULL)
		return;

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
		fixture_parse(&fx, lines, FEATURES_SOFT);
		if (fx.parsed)
			fixture_lower(&fx, "f");

		if (!fx.lowered) {
			fixture_close(&fx);
			continue;
		}

		semantic_functions++;
		for (form = 0;
		     form < 2;
		     form++) {
			if (form == 1 && !fixture_allocate(&fx, 0))
				break;

			for (number = 0;
			     number < SAMPLE_FLOATS;
			     number++) {
				operand = sample_operand(sample_floats[number], width);
				word_count = put_float_words(words, operand, width);
				machine_run(machine, &fx.func, words, word_count, 0);
				semantic_runs++;
				CHECK_U64(machine->failed, 0);

				/* The bits of the operand with the top bit of the value flipped. */
				if (width == 4) {
					expected = (uint64_t)words[0] ^ 0x80000000UL;
					actual = machine->reg[M68K_D0];
				} else {
					bits = ((uint64_t)words[0] << 32) | (uint64_t)words[1];
					expected = bits ^ ((uint64_t)0x80000000UL << 32);
					actual = ((uint64_t)machine->reg[M68K_D0] << 32) | (uint64_t)machine->reg[M68K_D1];
				}

				CHECK_U64(actual, expected);
			}
		}

		fixture_close(&fx);
	}

	free(machine);
}

/* The function of the property tests: every floating point operation of the IR, on floats and doubles. */
static const char *const every_operation_ir[] = {
	"func $f global (f64 v1, f64 v2, f32 v3, i32 v4) -> i32 {",
	"b0:",
	"  v5 = fadd.f64 v1, v2",
	"  v6 = fneg.f64 v5",
	"  v7 = fcmp.flt.f64 v6, v1",
	"  cbr v7, b1, b2",
	"b1:",
	"  v8 = fpext.f64.f32 v3",
	"  v9 = fptrunc.f32.f64 v8",
	"  v10 = sitofp.f64.i32 v4",
	"  v11 = uitofp.f32.i32 v4",
	"  v12 = fptosi.i32.f64 v10",
	"  v13 = fptoui.i32.f32 v9",
	"  v14 = fcmp.fne.f32 v11, v3",
	"  v15 = fsub.f32 v11, v3",
	"  v16 = fmul.f64 v10, v2",
	"  v17 = fdiv.f64 v16, v1",
	"  v18 = sitofp.f64.i64 0",
	"  v19 = fptosi.i64.f64 v17",
	"  ret v12",
	"b2:",
	"  ret 0",
	"}",
	NULL
};

/*
 * Counts the instructions of a machine function that are floating point instructions and the ones among
 * them that are outside the set the 68881, the 68882 and the 68040 share: a memory operand that is not a
 * single or a double, a data register or immediate of a width the move does not take, an arithmetic
 * operation or a predicate the code generator does not use.
 */
static void
count_float_instructions(
	const struct cg_func *func,
	unsigned *float_count,
	unsigned *bad_count)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned operand_number;
	int is_float;

	*float_count = 0;
	*bad_count = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			is_float = inst->opcode >= M68K_FMOVE && inst->opcode <= M68K_FMOVE_FPCR;
			if (!is_float)
				continue;

			(*float_count)++;
			for (operand_number = 0;
			     operand_number < inst->operand_count;
			     operand_number++) {
				/* A memory operand of a floating point instruction is a single or a double, never an extended or packed value. */
				if (inst->op[operand_number].kind == CG_OPD_MEM && inst->op[operand_number].size != 4 && inst->op[operand_number].size != 8)
					(*bad_count)++;

				/* A data register or an immediate is a byte, a half or a long. */
				if (inst->op[operand_number].kind == CG_OPD_IMM && inst->opcode != M68K_FARITH && inst->op[operand_number].size != 4)
					(*bad_count)++;
			}

			if (inst->opcode == M68K_FARITH && (inst->op[0].u.imm < M68K_FARITH_ADD || inst->op[0].u.imm > M68K_FARITH_DIV))
				(*bad_count)++;

			if ((inst->opcode == M68K_FBCC || inst->opcode == M68K_FSCC) && strcmp(predicate_names[inst->op[0].u.imm & 15], "?") == 0)
				(*bad_count)++;
		}
	}
}

/* Lowers the function of the property tests with the lowering of runtime operations under the given features, and counts its floating point instructions and its calls. */
static void
lower_every_operation(
	unsigned features,
	unsigned *float_count,
	unsigned *bad_count,
	unsigned *call_count,
	struct zc_buf *text)
{
	struct fixture fx;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	int status;

	*float_count = 0;
	*bad_count = 0;
	*call_count = 0;
	fixture_parse(&fx, every_operation_ir, features);
	if (fx.parsed) {
		status = ir_lower_run(&fx.module);
		CHECK_I64(status, 0);
		if (status == 0)
			fixture_lower(&fx, "f");
	}

	if (fx.lowered) {
		count_float_instructions(&fx.func, float_count, bad_count);
		for (block_number = 0;
		     block_number < cg_block_count(&fx.func);
		     block_number++) {
			block = cg_block_at(&fx.func, block_number);
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode == M68K_JSR)
					(*call_count)++;
			}
		}

		if (text != NULL)
			print_function(text, &fx.module, &fx.func);
	}

	fixture_close(&fx);
}

/* Checks that software floating point has no floating point instruction: the arithmetic, the comparisons and the conversions have become calls, and the negation is an exclusive or; the same function with the FPU has some. */
static void
test_soft_float_has_no_fpu(void)
{
	unsigned float_count;
	unsigned bad_count;
	unsigned call_count;

	lower_every_operation(FEATURES_SOFT, &float_count, &bad_count, &call_count, NULL);
	CHECK_U64(float_count, 0);
	CHECK(call_count > 8);

	/* With the FPU the arithmetic and the conversions that have an instruction are instructions, and only the others are calls. */
	lower_every_operation(FEATURES_881, &float_count, &bad_count, &call_count, NULL);
	CHECK_U64(float_count, 37);
	CHECK_U64(bad_count, 0);
	CHECK_U64(call_count, 4);
}

/* Checks that a 68030 with a 68881 or 68882 and a 68040 get the same instructions: the floating point instructions the two have in common, in the same places. */
static void
test_same_instructions_for_both_cpus(void)
{
	struct zc_buf first;
	struct zc_buf second;
	unsigned float_count;
	unsigned bad_count;
	unsigned call_count;

	zc_buf_init(&first);
	zc_buf_init(&second);
	lower_every_operation(FEATURES_881, &float_count, &bad_count, &call_count, &first);
	CHECK_U64(bad_count, 0);
	lower_every_operation(FEATURES_040, &float_count, &bad_count, &call_count, &second);
	CHECK_U64(bad_count, 0);
	CHECK(first.length > 0);
	CHECK_U64(first.length, second.length);
	if (first.length == second.length && first.length > 0)
		CHECK(memcmp(first.data, second.data, first.length) == 0);

	zc_buf_free(&first);
	zc_buf_free(&second);
}

/* Checks that the registers are allocated for the sequences with a control register save, a condition code byte and a floating point temporary: no virtual register is left, and no instruction of the sequence names a data register by number before allocation. */
static void
test_allocation(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f32 v2) -> i32 {",
		"b0:",
		"  v3 = fptosi.i32.f64 v1",
		"  v4 = fptosi.i16.f32 v2",
		"  v5 = fcmp.fle.f64 v1, v1",
		"  v6 = add.i32 v3, v5",
		"  ret v6",
		"}",
		NULL
	};
	struct fixture fx;

	fixture_parse(&fx, ir, FEATURES_881);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		CHECK(fixture_allocate(&fx, 1));
		CHECK_U64(count_virtual_registers(&fx.func), 0);
	}

	fixture_close(&fx);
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
	test_to_integer_text();
	test_float_width_text();
	test_soft_negation_text();
	sample_init();
	test_semantic_arithmetic();
	test_semantic_compare();
	test_semantic_conversions();
	test_semantic_constants();
	test_semantic_soft_negation();
	test_soft_float_has_no_fpu();
	test_same_instructions_for_both_cpus();
	test_allocation();

	/* The semantic tests must have run the functions they build, on enough inputs. */
	printf("  semantic tests: %lu functions, %lu runs\n", semantic_functions, semantic_runs);
	CHECK(semantic_functions > 100);
	CHECK(semantic_runs > 50000);

	/* Prints the summary line the test runner reads. */
	status = check_report("test_m68k_fp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
