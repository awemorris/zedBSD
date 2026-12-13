/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of i386 instruction selection and of the 64-bit register pairs.
 *
 * Every function is written as IR text, lowered, and its machine code is
 * printed one instruction per line as "block: OPCODE operands" and compared
 * with a text written by hand from the selection rules: operands are
 * written destination first; "vN" is virtual register N (the halves of the
 * 64-bit registers of the IR function come first, then the other registers
 * of the IR function in order, then the temporaries the selection makes),
 * "%name" a physical register, ".N" the width of the access in bytes, "sN" a
 * frame slot and "$name" a symbol.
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

/* Parses IR text into a fresh module of the i386 target (software floating point when soft is set); the lines end with NULL. */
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
	zc_diag_init(&fx->diag, "test_i386_isel", fx->log);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_i386, &fx->diag);
	fx->module.features = zc_target_i386.default_features & ~ZC_FEAT_SOFT_FLOAT;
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
	status = i386_lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, &i386_cg_target_ops);
	status = cg_verify(&fx->func, &i386_cg_target_ops, 0, &fx->diag);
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

	i386_operand_info(inst, info);
}
/* Checks lower integer binary: the two-address form of each integer operation, copies, and a result that is also the second operand. */
static void
test_lower_integer_binary(void)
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
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: MOV v2.4, v0.4",
		"1: ADD v2.4, v1.4",
		"1: MOV v3.4, v2.4",
		"1: SUB v3.4, $5",
		"1: MOV v4.4, v3.4",
		"1: AND v4.4, v0.4",
		"1: MOV v5.4, v4.4",
		"1: OR v5.4, v1.4",
		"1: MOV v6.4, v5.4",
		"1: XOR v6.4, v2.4",
		"1: MOV v7.4, v6.4",
		"1: NEG v7.4",
		"1: MOV v8.4, v7.4",
		"1: NOT v8.4",
		"1: MOV v9.4, v8.4",
		"1: MOV v10.4, $7",
		"1: MOV v11.4, v9.4",
		"1: ADD v11.4, v10.4",
		"1: JMP b2",
		"2: MOV %eax.4, v11.4",
		"2: RET mask=1",
		NULL
	};
	static const char *const result_is_second_operand_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v2 = sub.i32 v1, v2",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const result_is_second_operand_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: MOV v2.4, v0.4",
		"1: SUB v2.4, v1.4",
		"1: MOV v1.4, v2.4",
		"1: MOV %eax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const result_is_both_operands_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v1 = add.i32 v1, v1",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const result_is_both_operands_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: ADD v0.4, v0.4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("operations", operations_ir, "f", 0, 0, operations_expected);
	expect_function_with("result is second operand", result_is_second_operand_ir, "f", 0, 0, result_is_second_operand_expected);
	expect_function_with("result is both operands", result_is_both_operands_ir, "f", 0, 0, result_is_both_operands_expected);
}

/* Checks lower multiply: the multiplication: a constant factor in the three-operand form, the register form, and a byte product in a whole register. */
static void
test_lower_multiply(void)
{
	static const char *const constant_factors_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = mul.i32 v1, 12",
		"  v3 = mul.i32 3, v2",
		"  v4 = mul.i32 v3, v1",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const constant_factors_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: IMUL3 v1.4, v0.4, $12",
		"1: IMUL3 v2.4, v1.4, $3",
		"1: MOV v3.4, v2.4",
		"1: IMUL2 v3.4, v0.4",
		"1: MOV %eax.4, v3.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const byte_product_ir[] = {
		"func $f global (i8 v1, i8 v2) -> i8 {",
		"b0:",
		"  v3 = mul.i8 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const byte_product_expected[] = {
		"0: MOVZX v0.4, [%ebp+8].1",
		"0: MOVZX v1.4, [%ebp+12].1",
		"0: JMP b1",
		"1: MOV v2.4, v0.4",
		"1: IMUL2 v2.4, v1.4",
		"1: MOV %eax.4, v2.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const two_constants_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = mul.i32 3, 4",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const two_constants_expected[] = {
		"0: JMP b1",
		"1: MOV v1.4, $3",
		"1: IMUL3 v0.4, v1.4, $4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("constant factors", constant_factors_ir, "f", 0, 0, constant_factors_expected);
	expect_function_with("byte product", byte_product_ir, "f", 0, 0, byte_product_expected);
	expect_function_with("two constants", two_constants_ir, "f", 0, 0, two_constants_expected);
}

/* Checks lower division: division and remainder through eax and edx, and a narrow one done in 32 bits. */
static void
test_lower_division(void)
{
	static const char *const i32_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = sdiv.i32 v1, v2",
		"  v4 = srem.i32 v3, 7",
		"  v5 = udiv.i32 v4, v2",
		"  v6 = urem.i32 100, v5",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const i32_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: MOV %eax.4, v0.4",
		"1: CLTD %edx.4, %eax.4",
		"1: IDIV %eax.4, %edx.4, v1.4",
		"1: MOV v2.4, %eax.4",
		"1: MOV v6.4, $7",
		"1: MOV %eax.4, v2.4",
		"1: CLTD %edx.4, %eax.4",
		"1: IDIV %eax.4, %edx.4, v6.4",
		"1: MOV v3.4, %edx.4",
		"1: MOV %eax.4, v3.4",
		"1: MOV %edx.4, $0",
		"1: DIV %eax.4, %edx.4, v1.4",
		"1: MOV v4.4, %eax.4",
		"1: MOV %eax.4, $100",
		"1: MOV %edx.4, $0",
		"1: DIV %eax.4, %edx.4, v4.4",
		"1: MOV v5.4, %edx.4",
		"1: MOV %eax.4, v5.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const i16_ir[] = {
		"func $f global (i16 v1, i16 v2) -> i16 {",
		"b0:",
		"  v3 = udiv.i16 v1, v2",
		"  v4 = sdiv.i16 v3, 5",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const i16_expected[] = {
		"0: MOVZX v0.4, [%ebp+8].2",
		"0: MOVZX v1.4, [%ebp+12].2",
		"0: JMP b1",
		"1: MOV v4.4, v0.4",
		"1: AND v4.4, $65535",
		"1: MOV v5.4, v1.4",
		"1: AND v5.4, $65535",
		"1: MOV %eax.4, v4.4",
		"1: MOV %edx.4, $0",
		"1: DIV %eax.4, %edx.4, v5.4",
		"1: MOV v2.4, %eax.4",
		"1: MOVSX v6.4, v2.2",
		"1: MOV v7.4, $5",
		"1: MOV %eax.4, v6.4",
		"1: CLTD %edx.4, %eax.4",
		"1: IDIV %eax.4, %edx.4, v7.4",
		"1: MOV v3.4, %eax.4",
		"1: MOV %eax.4, v3.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("i32", i32_ir, "f", 0, 0, i32_expected);
	expect_function_with("i16", i16_ir, "f", 0, 0, i16_expected);
}

/* Checks lower shift: shifts by a constant and by cl, and the extension a narrow right shift needs. */
static void
test_lower_shift(void)
{
	static const char *const i32_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = shl.i32 v1, 3",
		"  v4 = lshr.i32 v3, v2",
		"  v5 = ashr.i32 v4, v2",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const i32_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: MOV v2.4, v0.4",
		"1: SHL v2.4, $3",
		"1: MOV %ecx.4, v1.4",
		"1: MOV v3.4, v2.4",
		"1: SHR v3.4, %ecx.1",
		"1: MOV %ecx.4, v1.4",
		"1: MOV v4.4, v3.4",
		"1: SAR v4.4, %ecx.1",
		"1: MOV %eax.4, v4.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const i8_ir[] = {
		"func $f global (i8 v1, i8 v2) -> i8 {",
		"b0:",
		"  v3 = lshr.i8 v1, 2",
		"  v4 = ashr.i8 v3, v2",
		"  v5 = shl.i8 v4, 1",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const i8_expected[] = {
		"0: MOVZX v0.4, [%ebp+8].1",
		"0: MOVZX v1.4, [%ebp+12].1",
		"0: JMP b1",
		"1: MOV v5.4, v0.4",
		"1: AND v5.4, $255",
		"1: MOV v2.4, v5.4",
		"1: SHR v2.4, $2",
		"1: MOV %ecx.4, v1.4",
		"1: MOV v6.4, v2.4",
		"1: SHL v6.4, $24",
		"1: SAR v6.4, $24",
		"1: MOV v3.4, v6.4",
		"1: SAR v3.4, %ecx.1",
		"1: MOV v4.4, v3.4",
		"1: SHL v4.4, $1",
		"1: MOV %eax.4, v4.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("i32", i32_ir, "f", 0, 0, i32_expected);
	expect_function_with("i8", i8_ir, "f", 0, 0, i8_expected);
}

/* Checks lower icmp: comparisons: fused with a branch, made into a value through al, with a constant first, and of narrow values in their extension. */
static void
test_lower_icmp(void)
{
	static const char *const fused_branch_ir[] = {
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
	static const char *const fused_branch_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: CMP v0.4, v1.4",
		"1: JCC L, b2",
		"1: JMP b3",
		"2: MOV %eax.4, $1",
		"2: RET mask=1",
		"3: MOV %eax.4, $2",
		"3: RET mask=1",
		NULL
	};
	static const char *const value_and_constant_first_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  v4 = icmp.uge.i32 v1, 7",
		"  ret v4",
		"b2:",
		"  v5 = icmp.eq.i32 5, v2",
		"  v6 = icmp.ne.i32 v1, v2",
		"  v7 = add.i32 v5, v6",
		"  v8 = add.i32 v3, v7",
		"  ret v8",
		"}",
		NULL
	};
	static const char *const value_and_constant_first_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: CMP v0.4, v1.4",
		"1: SETCC %eax.1, L",
		"1: MOVZX v2.4, %eax.1",
		"1: TEST v2.4, v2.4",
		"1: JCC NE, b2",
		"1: JMP b3",
		"2: CMP v0.4, $7",
		"2: SETCC %eax.1, AE",
		"2: MOVZX v3.4, %eax.1",
		"2: MOV %eax.4, v3.4",
		"2: RET mask=1",
		"3: MOV v8.4, $5",
		"3: CMP v8.4, v1.4",
		"3: SETCC %eax.1, E",
		"3: MOVZX v4.4, %eax.1",
		"3: CMP v0.4, v1.4",
		"3: SETCC %eax.1, NE",
		"3: MOVZX v5.4, %eax.1",
		"3: MOV v6.4, v4.4",
		"3: ADD v6.4, v5.4",
		"3: MOV v7.4, v2.4",
		"3: ADD v7.4, v6.4",
		"3: MOV %eax.4, v7.4",
		"3: RET mask=1",
		NULL
	};
	static const char *const narrow_ir[] = {
		"func $f global (i8 v1, i8 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i8 v1, v2",
		"  v4 = icmp.ult.i8 v1, 200",
		"  v5 = icmp.eq.i8 v1, v2",
		"  v6 = add.i32 v3, v4",
		"  v7 = add.i32 v6, v5",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MOVZX v0.4, [%ebp+8].1",
		"0: MOVZX v1.4, [%ebp+12].1",
		"0: JMP b1",
		"1: MOV v7.4, v0.4",
		"1: SHL v7.4, $24",
		"1: SAR v7.4, $24",
		"1: MOV v8.4, v1.4",
		"1: SHL v8.4, $24",
		"1: SAR v8.4, $24",
		"1: CMP v7.4, v8.4",
		"1: SETCC %eax.1, L",
		"1: MOVZX v2.4, %eax.1",
		"1: MOV v9.4, v0.4",
		"1: AND v9.4, $255",
		"1: CMP v9.4, $200",
		"1: SETCC %eax.1, B",
		"1: MOVZX v3.4, %eax.1",
		"1: MOV v10.4, v0.4",
		"1: AND v10.4, $255",
		"1: MOV v11.4, v1.4",
		"1: AND v11.4, $255",
		"1: CMP v10.4, v11.4",
		"1: SETCC %eax.1, E",
		"1: MOVZX v4.4, %eax.1",
		"1: MOV v5.4, v2.4",
		"1: ADD v5.4, v3.4",
		"1: MOV v6.4, v5.4",
		"1: ADD v6.4, v4.4",
		"1: MOV %eax.4, v6.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const narrow_negative_constant_ir[] = {
		"func $f global (i8 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.ult.i8 v1, -56",
		"  v3 = icmp.slt.i8 v1, -56",
		"  v4 = add.i32 v2, v3",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const narrow_negative_constant_expected[] = {
		"0: MOVZX v0.4, [%ebp+8].1",
		"0: JMP b1",
		"1: MOV v4.4, v0.4",
		"1: AND v4.4, $255",
		"1: CMP v4.4, $200",
		"1: SETCC %eax.1, B",
		"1: MOVZX v1.4, %eax.1",
		"1: MOV v5.4, v0.4",
		"1: SHL v5.4, $24",
		"1: SAR v5.4, $24",
		"1: CMP v5.4, $-56",
		"1: SETCC %eax.1, L",
		"1: MOVZX v2.4, %eax.1",
		"1: MOV v3.4, v1.4",
		"1: ADD v3.4, v2.4",
		"1: MOV %eax.4, v3.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("fused branch", fused_branch_ir, "f", 0, 0, fused_branch_expected);
	expect_function_with("value and constant first", value_and_constant_first_ir, "f", 0, 0, value_and_constant_first_expected);
	expect_function_with("narrow", narrow_ir, "f", 0, 0, narrow_expected);
	expect_function_with("narrow negative constant", narrow_negative_constant_ir, "f", 0, 0, narrow_negative_constant_expected);
}

/* Checks lower branch on value: a branch on a value tests it against zero, a branch on a constant goes one way, and an unreachable block jumps to itself. */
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
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: TEST v0.4, v0.4",
		"1: JCC NE, b2",
		"1: JMP b3",
		"2: MOV %eax.4, $1",
		"2: RET mask=1",
		"3: MOV %eax.4, $2",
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
		"2: MOV %eax.4, $1",
		"2: RET mask=1",
		"3: MOV %eax.4, $2",
		"3: RET mask=1",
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
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: TEST v0.4, v0.4",
		"1: JCC NE, b2",
		"1: JMP b3",
		"2: MOV %eax.4, $1",
		"2: RET mask=1",
		"3: JMP b3",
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
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV v1.4, v0.4",
		"1: ADD v1.4, $1",
		"1: TEST v1.4, v1.4",
		"1: JCC NE, b2",
		"1: JMP b3",
		"2: MOV %eax.4, $1",
		"2: RET mask=1",
		"3: MOV %eax.4, $2",
		"3: RET mask=1",
		NULL
	};

	expect_function_with("test", test_ir, "f", 0, 0, test_expected);
	expect_function_with("constant", constant_ir, "f", 0, 0, constant_expected);
	expect_function_with("unreachable", unreachable_ir, "f", 0, 0, unreachable_expected);
	expect_function_with("not a comparison", not_a_comparison_ir, "f", 0, 0, not_a_comparison_expected);
}

/* Checks lower conversions: sign extension, zero extension and truncation between integers of up to 32 bits. */
static void
test_lower_conversions(void)
{
	static const char *const conversions_ir[] = {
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
	static const char *const conversions_expected[] = {
		"0: MOVZX v0.4, [%ebp+8].1",
		"0: MOVZX v1.4, [%ebp+12].2",
		"0: MOV v2.4, [%ebp+16].4",
		"0: JMP b1",
		"1: MOV v3.4, v0.4",
		"1: SHL v3.4, $24",
		"1: SAR v3.4, $24",
		"1: MOVSX v4.4, v1.2",
		"1: MOV v5.4, v0.4",
		"1: AND v5.4, $255",
		"1: MOV v6.4, v1.4",
		"1: AND v6.4, $65535",
		"1: MOV v7.4, v2.4",
		"1: MOV v8.4, v2.4",
		"1: MOV v9.4, v0.4",
		"1: SHL v9.4, $24",
		"1: SAR v9.4, $24",
		"1: MOV v10.4, $200",
		"1: MOV v11.4, $-56",
		"1: MOV v12.4, v3.4",
		"1: ADD v12.4, v4.4",
		"1: MOV %eax.4, v12.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("conversions", conversions_ir, "f", 0, 0, conversions_expected);
}

/* Checks lower load store sizes: loads and stores of each size: a byte is stored through edx, a constant is stored as it is. */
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
		"  ret v4",
		"}",
		NULL
	};
	static const char *const sizes_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOVZX v1.4, [v0+0].1",
		"1: MOVZX v2.4, [v0+2].2",
		"1: MOV v3.4, [v0+4].4",
		"1: MOV [v0+16].1, $7",
		"1: MOV %edx.4, v1.4",
		"1: MOV [v0+17].1, %edx.1",
		"1: MOV [v0+18].2, v2.2",
		"1: MOV [v0+20].2, $9",
		"1: MOV [v0+24].4, v3.4",
		"1: MOV [v0+28].4, $77",
		"1: MOV %eax.4, v3.4",
		"1: RET mask=1",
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
		"0: JMP b1",
		"1: MOV v0.4, $d+4 pcrel",
		"1: MOV v2.4, [$d+0 pcrel].4",
		"1: MOV v3.4, [$ext+0 pcrel].4",
		"1: MOV v4.4, $ext+16 pcrel",
		"1: MOV [$ext+8 pcrel].4, v4.4",
		"1: MOV v5.4, v0.4",
		"1: ADD v5.4, v2.4",
		"1: MOV %eax.4, v5.4",
		"1: RET mask=1",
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
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: MOV [v0+0].4, $5",
		"1: MOV [%esp+0].4, v0.4",
		"1: CALL $g+0 call, {stack=16}",
		"1: MOV %eax.4, $0",
		"1: RET mask=1",
		NULL
	};
	static const char *const address_defined_twice_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"  slot s0 size 8 align 4 taken",
		"  slot s1 size 8 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  v3 = load.i32 [v2+0] align 4",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const address_defined_twice_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: LEA v1.4, [s0+0].4",
		"1: LEA v1.4, [s1+0].4",
		"1: MOV v2.4, [v1+0].4",
		"1: MOV %eax.4, v2.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("symbols", symbols_ir, "f", 0, 0, symbols_expected);
	expect_function_with("address used twice", address_used_twice_ir, "f", 0, 0, address_used_twice_expected);
	expect_function_with("address defined twice", address_defined_twice_ir, "f", 0, 0, address_defined_twice_expected);
}

/* Checks lower calls: calls: arguments in the outgoing area, a direct call and an indirect one, and the result from eax. */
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
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV [%esp+0].4, v0.4",
		"1: CALL $g+0 call, {stack=16}",
		"1: MOV v1.4, %eax.4",
		"1: MOV [%esp+0].4, v1.4",
		"1: MOV [%esp+4].4, $5",
		"1: CALL v0.4, {stack=16}",
		"1: MOV v2.4, %eax.4",
		"1: CALL $g+0 call, {stack=0}",
		"1: MOV %eax.4, v2.4",
		"1: RET mask=1",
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
		"0: MOVZX v0.4, [%ebp+8].1",
		"0: MOVZX v1.4, [%ebp+12].2",
		"0: JMP b1",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, v1.4",
		"1: MOV [%esp+8].4, $3",
		"1: CALL $g+0 call, {stack=16}",
		"1: MOV v2.4, %eax.4",
		"1: MOV %eax.4, v2.4",
		"1: RET mask=1",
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
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, $7",
		"1: CALL $g+0 call, {stack=16}",
		"1: MOV v1.4, %eax.4",
		"1: MOV %eax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const call_targets_ir[] = {
		"declare func $ext",
		"func $local_one local () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $exported global () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $hidden_one global hidden () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $f global () -> void {",
		"b0:",
		"  call.void $ext()",
		"  call.void $local_one()",
		"  call.void $exported()",
		"  call.void $hidden_one()",
		"  ret",
		"}",
		NULL
	};
	static const char *const call_targets_expected[] = {
		"0: JMP b1",
		"1: CALL $ext+0 call, {stack=0}",
		"1: CALL $local_one+0 pcrel, {stack=0}",
		"1: CALL $exported+0 call, {stack=0}",
		"1: CALL $hidden_one+0 pcrel, {stack=0}",
		"1: RET mask=0",
		NULL
	};

	expect_function_with("direct and indirect", direct_and_indirect_ir, "f", 0, 0, direct_and_indirect_expected);
	expect_function_with("narrow arguments without extension", narrow_arguments_without_extension_ir, "f", 0, 0, narrow_arguments_without_extension_expected);
	expect_function_with("variadic", variadic_ir, "f", 0, 0, variadic_expected);
	expect_function_with("call targets", call_targets_ir, "f", 0, 0, call_targets_expected);
}

/* Checks lower integer pair arithmetic: a 64-bit add, subtract and negate: the carry chain over the two halves, with the halves of the IR registers numbered first. */
static void
test_lower_integer_pair_arithmetic(void)
{
	static const char *const add_sub_neg_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = add.i64 v1, v2",
		"  v4 = sub.i64 v3, v2",
		"  v5 = add.i64 v4, 0x100000005",
		"  v6 = neg.i64 v5",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const add_sub_neg_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: MOV v3.4, [%ebp+20].4",
		"0: JMP b1",
		"1: MOV v4.4, v0.4",
		"1: ADD v4.4, v2.4",
		"1: MOV v5.4, v1.4",
		"1: ADC v5.4, v3.4",
		"1: MOV v6.4, v4.4",
		"1: SUB v6.4, v2.4",
		"1: MOV v7.4, v5.4",
		"1: SBB v7.4, v3.4",
		"1: MOV v8.4, v6.4",
		"1: ADD v8.4, $5",
		"1: MOV v9.4, v7.4",
		"1: ADC v9.4, $1",
		"1: MOV v10.4, v8.4",
		"1: MOV v11.4, v9.4",
		"1: NEG v10.4",
		"1: ADC v11.4, $0",
		"1: NEG v11.4",
		"1: MOV %eax.4, v10.4",
		"1: MOV %edx.4, v11.4",
		"1: RET mask=3",
		NULL
	};
	static const char *const result_is_an_operand_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v2 = sub.i64 v1, v2",
		"  v1 = add.i64 v1, v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const result_is_an_operand_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: MOV v3.4, [%ebp+20].4",
		"0: JMP b1",
		"1: MOV v4.4, v0.4",
		"1: SUB v4.4, v2.4",
		"1: MOV v2.4, v4.4",
		"1: MOV v5.4, v1.4",
		"1: SBB v5.4, v3.4",
		"1: MOV v3.4, v5.4",
		"1: ADD v0.4, v0.4",
		"1: ADC v1.4, v1.4",
		"1: MOV %eax.4, v2.4",
		"1: MOV %edx.4, v3.4",
		"1: RET mask=3",
		NULL
	};

	expect_function_with("add sub neg", add_sub_neg_ir, "f", 0, 0, add_sub_neg_expected);
	expect_function_with("result is an operand", result_is_an_operand_ir, "f", 0, 0, result_is_an_operand_expected);
}

/* Checks lower integer pair logic: a 64-bit and, or, exclusive or and complement, half by half. */
static void
test_lower_integer_pair_logic(void)
{
	static const char *const logic_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = and.i64 v1, v2",
		"  v4 = or.i64 v3, 0xff00000000000001",
		"  v5 = xor.i64 v4, v3",
		"  v6 = not.i64 v5",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const logic_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: MOV v3.4, [%ebp+20].4",
		"0: JMP b1",
		"1: MOV v4.4, v0.4",
		"1: AND v4.4, v2.4",
		"1: MOV v5.4, v1.4",
		"1: AND v5.4, v3.4",
		"1: MOV v6.4, v4.4",
		"1: OR v6.4, $1",
		"1: MOV v7.4, v5.4",
		"1: OR v7.4, $-16777216",
		"1: MOV v8.4, v6.4",
		"1: XOR v8.4, v4.4",
		"1: MOV v9.4, v7.4",
		"1: XOR v9.4, v5.4",
		"1: MOV v10.4, v8.4",
		"1: NOT v10.4",
		"1: MOV v11.4, v9.4",
		"1: NOT v11.4",
		"1: MOV %eax.4, v10.4",
		"1: MOV %edx.4, v11.4",
		"1: RET mask=3",
		NULL
	};

	expect_function_with("logic", logic_ir, "f", 0, 0, logic_expected);
}

/* Checks lower integer pair shift: a 64-bit shift by a constant: below 32 with a double shift, 32 and above by moving a half. */
static void
test_lower_integer_pair_shift(void)
{
	static const char *const shift_left_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = shl.i64 v1, 5",
		"  v3 = shl.i64 v2, 32",
		"  v4 = shl.i64 v3, 40",
		"  v5 = shl.i64 v4, 0",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const shift_left_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: MOV v2.4, v0.4",
		"1: MOV v3.4, v1.4",
		"1: SHLD v3.4, v2.4, $5",
		"1: SHL v2.4, $5",
		"1: MOV v5.4, v2.4",
		"1: MOV v4.4, $0",
		"1: MOV v7.4, v4.4",
		"1: SHL v7.4, $8",
		"1: MOV v6.4, $0",
		"1: MOV v8.4, v6.4",
		"1: MOV v9.4, v7.4",
		"1: MOV %eax.4, v8.4",
		"1: MOV %edx.4, v9.4",
		"1: RET mask=3",
		NULL
	};
	static const char *const logical_shift_right_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = lshr.i64 v1, 5",
		"  v3 = lshr.i64 v2, 32",
		"  v4 = lshr.i64 v3, 40",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const logical_shift_right_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: MOV v2.4, v0.4",
		"1: MOV v3.4, v1.4",
		"1: SHRD v2.4, v3.4, $5",
		"1: SHR v3.4, $5",
		"1: MOV v4.4, v3.4",
		"1: MOV v5.4, $0",
		"1: MOV v6.4, v5.4",
		"1: SHR v6.4, $8",
		"1: MOV v7.4, $0",
		"1: MOV %eax.4, v6.4",
		"1: MOV %edx.4, v7.4",
		"1: RET mask=3",
		NULL
	};
	static const char *const arithmetic_shift_right_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = ashr.i64 v1, 5",
		"  v3 = ashr.i64 v2, 32",
		"  v4 = ashr.i64 v3, 40",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const arithmetic_shift_right_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: MOV v2.4, v0.4",
		"1: MOV v3.4, v1.4",
		"1: SHRD v2.4, v3.4, $5",
		"1: SAR v3.4, $5",
		"1: MOV v4.4, v3.4",
		"1: MOV v5.4, v3.4",
		"1: SAR v5.4, $31",
		"1: MOV v6.4, v5.4",
		"1: SAR v6.4, $8",
		"1: MOV v7.4, v5.4",
		"1: SAR v7.4, $31",
		"1: MOV %eax.4, v6.4",
		"1: MOV %edx.4, v7.4",
		"1: RET mask=3",
		NULL
	};

	expect_function_with("shift left", shift_left_ir, "f", 0, 0, shift_left_expected);
	expect_function_with("logical shift right", logical_shift_right_ir, "f", 0, 0, logical_shift_right_expected);
	expect_function_with("arithmetic shift right", arithmetic_shift_right_ir, "f", 0, 0, arithmetic_shift_right_expected);
}

/* Checks lower integer pair compare: a 64-bit comparison: equality through the exclusive or of the halves, an order through a compare and a subtract with borrow, a "greater" as a "less" with the operands exchanged. */
static void
test_lower_integer_pair_compare(void)
{
	static const char *const orders_and_equality_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  v4 = icmp.sgt.i64 v1, v2",
		"  v5 = icmp.sge.i64 v1, v2",
		"  v6 = icmp.sle.i64 v1, v2",
		"  v7 = icmp.ult.i64 v1, v2",
		"  v8 = icmp.ugt.i64 v1, v2",
		"  v9 = icmp.uge.i64 v1, v2",
		"  v10 = icmp.ule.i64 v1, 0x100000000",
		"  v11 = add.i32 v4, v5",
		"  v12 = add.i32 v11, v6",
		"  v13 = add.i32 v12, v7",
		"  v14 = add.i32 v13, v8",
		"  v15 = add.i32 v14, v9",
		"  v16 = add.i32 v15, v10",
		"  ret v16",
		"b2:",
		"  v17 = icmp.eq.i64 v1, v2",
		"  v18 = icmp.ne.i64 v1, 0x300000002",
		"  v19 = icmp.eq.i64 5, v2",
		"  cbr v17, b1, b3",
		"b3:",
		"  v20 = add.i32 v18, v19",
		"  ret v20",
		"}",
		NULL
	};
	static const char *const orders_and_equality_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: MOV v3.4, [%ebp+20].4",
		"0: JMP b1",
		"1: CMP v0.4, v2.4",
		"1: MOV v22.4, v1.4",
		"1: SBB v22.4, v3.4",
		"1: JCC L, b2",
		"1: JMP b3",
		"2: CMP v2.4, v0.4",
		"2: MOV v23.4, v3.4",
		"2: SBB v23.4, v1.4",
		"2: SETCC %eax.1, L",
		"2: MOVZX v5.4, %eax.1",
		"2: CMP v0.4, v2.4",
		"2: MOV v24.4, v1.4",
		"2: SBB v24.4, v3.4",
		"2: SETCC %eax.1, GE",
		"2: MOVZX v6.4, %eax.1",
		"2: CMP v2.4, v0.4",
		"2: MOV v25.4, v3.4",
		"2: SBB v25.4, v1.4",
		"2: SETCC %eax.1, GE",
		"2: MOVZX v7.4, %eax.1",
		"2: CMP v0.4, v2.4",
		"2: MOV v26.4, v1.4",
		"2: SBB v26.4, v3.4",
		"2: SETCC %eax.1, B",
		"2: MOVZX v8.4, %eax.1",
		"2: CMP v2.4, v0.4",
		"2: MOV v27.4, v3.4",
		"2: SBB v27.4, v1.4",
		"2: SETCC %eax.1, B",
		"2: MOVZX v9.4, %eax.1",
		"2: CMP v0.4, v2.4",
		"2: MOV v28.4, v1.4",
		"2: SBB v28.4, v3.4",
		"2: SETCC %eax.1, AE",
		"2: MOVZX v10.4, %eax.1",
		"2: MOV v29.4, $0",
		"2: CMP v29.4, v0.4",
		"2: MOV v30.4, $1",
		"2: SBB v30.4, v1.4",
		"2: SETCC %eax.1, AE",
		"2: MOVZX v11.4, %eax.1",
		"2: MOV v12.4, v5.4",
		"2: ADD v12.4, v6.4",
		"2: MOV v13.4, v12.4",
		"2: ADD v13.4, v7.4",
		"2: MOV v14.4, v13.4",
		"2: ADD v14.4, v8.4",
		"2: MOV v15.4, v14.4",
		"2: ADD v15.4, v9.4",
		"2: MOV v16.4, v15.4",
		"2: ADD v16.4, v10.4",
		"2: MOV v17.4, v16.4",
		"2: ADD v17.4, v11.4",
		"2: MOV %eax.4, v17.4",
		"2: RET mask=1",
		"3: MOV v31.4, v0.4",
		"3: XOR v31.4, v2.4",
		"3: MOV v32.4, v1.4",
		"3: XOR v32.4, v3.4",
		"3: OR v31.4, v32.4",
		"3: SETCC %eax.1, E",
		"3: MOVZX v18.4, %eax.1",
		"3: MOV v33.4, v0.4",
		"3: XOR v33.4, $2",
		"3: MOV v34.4, v1.4",
		"3: XOR v34.4, $3",
		"3: OR v33.4, v34.4",
		"3: SETCC %eax.1, NE",
		"3: MOVZX v19.4, %eax.1",
		"3: MOV v35.4, v2.4",
		"3: XOR v35.4, $5",
		"3: MOV v36.4, v3.4",
		"3: XOR v36.4, $0",
		"3: OR v35.4, v36.4",
		"3: SETCC %eax.1, E",
		"3: MOVZX v20.4, %eax.1",
		"3: TEST v18.4, v18.4",
		"3: JCC NE, b2",
		"3: JMP b4",
		"4: MOV v21.4, v19.4",
		"4: ADD v21.4, v20.4",
		"4: MOV %eax.4, v21.4",
		"4: RET mask=1",
		NULL
	};

	expect_function_with("orders and equality", orders_and_equality_ir, "f", 0, 0, orders_and_equality_expected);
}

/* Checks lower integer pair convert: conversions to and from 64 bits: a narrow source is extended to a word first. */
static void
test_lower_integer_pair_convert(void)
{
	static const char *const conversions_ir[] = {
		"func $f global (i8 v1, i16 v2, i32 v3, i64 v4) -> i64 {",
		"b0:",
		"  v5 = sext.i64.i32 v3",
		"  v6 = zext.i64.i32 v3",
		"  v7 = sext.i64.i8 v1",
		"  v8 = zext.i64.i16 v2",
		"  v9 = trunc.i32.i64 v4",
		"  v10 = trunc.i8.i64 v4",
		"  v11 = sext.i64.i32 -2",
		"  v12 = zext.i64.i8 255",
		"  v13 = trunc.i32.i64 0x123456789",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const conversions_expected[] = {
		"0: MOVZX v14.4, [%ebp+8].1",
		"0: MOVZX v15.4, [%ebp+12].2",
		"0: MOV v16.4, [%ebp+16].4",
		"0: MOV v0.4, [%ebp+20].4",
		"0: MOV v1.4, [%ebp+24].4",
		"0: JMP b1",
		"1: MOV v2.4, v16.4",
		"1: MOV v3.4, v16.4",
		"1: SAR v3.4, $31",
		"1: MOV v4.4, v16.4",
		"1: MOV v5.4, $0",
		"1: MOV v20.4, v14.4",
		"1: SHL v20.4, $24",
		"1: SAR v20.4, $24",
		"1: MOV v6.4, v20.4",
		"1: MOV v7.4, v20.4",
		"1: SAR v7.4, $31",
		"1: MOV v21.4, v15.4",
		"1: AND v21.4, $65535",
		"1: MOV v8.4, v21.4",
		"1: MOV v9.4, $0",
		"1: MOV v17.4, v0.4",
		"1: MOV v18.4, v0.4",
		"1: MOV v10.4, $-2",
		"1: MOV v11.4, $-1",
		"1: MOV v12.4, $255",
		"1: MOV v13.4, $0",
		"1: MOV v19.4, $591751049",
		"1: MOV %eax.4, v2.4",
		"1: MOV %edx.4, v3.4",
		"1: RET mask=3",
		NULL
	};
	static const char *const half_and_negative_constants_ir[] = {
		"func $f global (i16 v1) -> i64 {",
		"b0:",
		"  v2 = sext.i64.i16 v1",
		"  v3 = zext.i64.i8 -1",
		"  v4 = sext.i64.i8 -1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const half_and_negative_constants_expected[] = {
		"0: MOVZX v6.4, [%ebp+8].2",
		"0: JMP b1",
		"1: MOVSX v7.4, v6.2",
		"1: MOV v0.4, v7.4",
		"1: MOV v1.4, v7.4",
		"1: SAR v1.4, $31",
		"1: MOV v2.4, $255",
		"1: MOV v3.4, $0",
		"1: MOV v4.4, $-1",
		"1: MOV v5.4, $-1",
		"1: MOV %eax.4, v0.4",
		"1: MOV %edx.4, v1.4",
		"1: RET mask=3",
		NULL
	};

	expect_function_with("conversions", conversions_ir, "f", 0, 0, conversions_expected);
	expect_function_with("half and negative constants", half_and_negative_constants_ir, "f", 0, 0, half_and_negative_constants_expected);
}

/* Checks lower integer pair memory: a 64-bit load, store, copy and constant: two words, the low one first. */
static void
test_lower_integer_pair_memory(void)
{
	static const char *const memory_ir[] = {
		"func $f global (i32 v1) -> i64 {",
		"b0:",
		"  v2 = load.i64 [v1+8] align 4",
		"  store.i64 [v1+24], v2 align 4",
		"  store.i64 [v1+32], 0x100000002 align 4",
		"  v3 = copy.i64 v2",
		"  v4 = const.i64 0x500000006",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const memory_expected[] = {
		"0: MOV v6.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV v0.4, [v6+8].4",
		"1: MOV v1.4, [v6+12].4",
		"1: MOV [v6+24].4, v0.4",
		"1: MOV [v6+28].4, v1.4",
		"1: MOV [v6+32].4, $2",
		"1: MOV [v6+36].4, $1",
		"1: MOV v2.4, v0.4",
		"1: MOV v3.4, v1.4",
		"1: MOV v4.4, $6",
		"1: MOV v5.4, $5",
		"1: MOV %eax.4, v2.4",
		"1: MOV %edx.4, v3.4",
		"1: RET mask=3",
		NULL
	};

	expect_function_with("memory", memory_ir, "f", 0, 0, memory_expected);
}

/* Checks lower integer pair call: a 64-bit argument takes two words, and a 64-bit result comes back in edx:eax. */
static void
test_lower_integer_pair_call(void)
{
	static const char *const call_ir[] = {
		"declare func $g",
		"func $f global (i64 v1, i32 v2) -> i64 {",
		"b0:",
		"  v3 = call.i64 $g(i64 v1, i32 v2, i64 7)",
		"  v4 = call.i64 $g(i64 v3)",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const call_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v6.4, [%ebp+16].4",
		"0: JMP b1",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, v1.4",
		"1: MOV [%esp+8].4, v6.4",
		"1: MOV [%esp+12].4, $7",
		"1: MOV [%esp+16].4, $0",
		"1: CALL $g+0 call, {stack=32}",
		"1: MOV v2.4, %eax.4",
		"1: MOV v3.4, %edx.4",
		"1: MOV [%esp+0].4, v2.4",
		"1: MOV [%esp+4].4, v3.4",
		"1: CALL $g+0 call, {stack=16}",
		"1: MOV v4.4, %eax.4",
		"1: MOV v5.4, %edx.4",
		"1: MOV %eax.4, v4.4",
		"1: MOV %edx.4, v5.4",
		"1: RET mask=3",
		NULL
	};

	expect_function_with("call", call_ir, "f", 0, 0, call_expected);
}

/* Checks lower switch table: a dense switch is a jump table behind a range check. */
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
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV v1.4, v0.4",
		"1: SUB v1.4, $1",
		"1: CMP v1.4, $4",
		"1: JCC A, b5",
		"1: JMP b6",
		"2: MOV %eax.4, $10",
		"2: RET mask=1",
		"3: MOV %eax.4, $20",
		"3: RET mask=1",
		"4: MOV %eax.4, $30",
		"4: RET mask=1",
		"5: MOV %eax.4, $0",
		"5: RET mask=1",
		"6: JMP_TABLE v1.4, $0",
		"6: JT_TARGET b2",
		"6: JT_TARGET b3",
		"6: JT_TARGET b4",
		"6: JT_TARGET b5",
		"6: JT_TARGET b2",
		NULL
	};

	expect_function_with("table", table_ir, "f", 0, 0, table_expected);
}

/* Checks lower switch chain: a sparse or narrow switch is a chain of compares; a constant selector goes straight to its block. */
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
		"0: MOVZX v0.4, [%ebp+8].1",
		"0: JMP b1",
		"1: MOV v1.4, v0.4",
		"1: AND v1.4, $255",
		"1: CMP v1.4, $1",
		"1: JCC E, b2",
		"1: JMP b5",
		"2: MOV %eax.4, $10",
		"2: RET mask=1",
		"3: MOV %eax.4, $20",
		"3: RET mask=1",
		"4: MOV %eax.4, $0",
		"4: RET mask=1",
		"5: CMP v1.4, $100",
		"5: JCC E, b3",
		"5: JMP b4",
		NULL
	};
	static const char *const constant_selector_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 7 [1: b1, 7: b2] default b3",
		"b1:",
		"  ret 10",
		"b2:",
		"  ret 20",
		"b3:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const constant_selector_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: JMP b3",
		"2: MOV %eax.4, $10",
		"2: RET mask=1",
		"3: MOV %eax.4, $20",
		"3: RET mask=1",
		"4: MOV %eax.4, $0",
		"4: RET mask=1",
		NULL
	};
	static const char *const wide_selector_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  switch.i64 v1 [1: b1, 0x100000000: b2] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		NULL
	};
	static const char *const wide_selector_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: CMP v0.4, $1",
		"1: JCC NE, b5",
		"1: JMP b6",
		"2: MOV %eax.4, $1",
		"2: RET mask=1",
		"3: MOV %eax.4, $2",
		"3: RET mask=1",
		"4: MOV %eax.4, $3",
		"4: RET mask=1",
		"5: CMP v0.4, $0",
		"5: JCC NE, b4",
		"5: JMP b7",
		"6: CMP v1.4, $0",
		"6: JCC E, b2",
		"6: JMP b5",
		"7: CMP v1.4, $1",
		"7: JCC E, b3",
		"7: JMP b4",
		NULL
	};
	static const char *const sparse_cases_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  switch.i32 v1 [1: b1, 100: b2, 1000: b1, 2000: b2] default b3",
		"b1:",
		"  ret 10",
		"b2:",
		"  ret 20",
		"b3:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const sparse_cases_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: CMP v0.4, $1",
		"1: JCC E, b2",
		"1: JMP b5",
		"2: MOV %eax.4, $10",
		"2: RET mask=1",
		"3: MOV %eax.4, $20",
		"3: RET mask=1",
		"4: MOV %eax.4, $0",
		"4: RET mask=1",
		"5: CMP v0.4, $100",
		"5: JCC E, b3",
		"5: JMP b6",
		"6: CMP v0.4, $1000",
		"6: JCC E, b2",
		"6: JMP b7",
		"7: CMP v0.4, $2000",
		"7: JCC E, b3",
		"7: JMP b4",
		NULL
	};

	expect_function_with("narrow chain", narrow_chain_ir, "f", 0, 0, narrow_chain_expected);
	expect_function_with("constant selector", constant_selector_ir, "f", 0, 0, constant_selector_expected);
	expect_function_with("wide selector", wide_selector_ir, "f", 0, 0, wide_selector_expected);
	expect_function_with("sparse cases", sparse_cases_ir, "f", 0, 0, sparse_cases_expected);
}

/* Checks lower struct arguments: aggregates: passed by value in the argument area, rebuilt in a slot by the callee. */
static void
test_lower_struct_arguments(void)
{
	static const char *const call_with_aggregates_ir[] = {
		"agg A0 size 12 align 4",
		"agg A1 size 40 align 4",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 12 align 4 taken",
		"  slot s1 size 40 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  call.void $g(blk A0 v1, blk A1 v2, i32 7)",
		"  ret",
		"}",
		NULL
	};
	static const char *const call_with_aggregates_expected[] = {
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: LEA v1.4, [s1+0].4",
		"1: MOV v2.4, [v0+0].4",
		"1: MOV [%esp+0].4, v2.4",
		"1: MOV v2.4, [v0+4].4",
		"1: MOV [%esp+4].4, v2.4",
		"1: MOV v2.4, [v0+8].4",
		"1: MOV [%esp+8].4, v2.4",
		"1: MOV v3.4, [v1+0].4",
		"1: MOV [%esp+12].4, v3.4",
		"1: MOV v3.4, [v1+4].4",
		"1: MOV [%esp+16].4, v3.4",
		"1: MOV v3.4, [v1+8].4",
		"1: MOV [%esp+20].4, v3.4",
		"1: MOV v3.4, [v1+12].4",
		"1: MOV [%esp+24].4, v3.4",
		"1: MOV v3.4, [v1+16].4",
		"1: MOV [%esp+28].4, v3.4",
		"1: MOV v3.4, [v1+20].4",
		"1: MOV [%esp+32].4, v3.4",
		"1: MOV v3.4, [v1+24].4",
		"1: MOV [%esp+36].4, v3.4",
		"1: MOV v3.4, [v1+28].4",
		"1: MOV [%esp+40].4, v3.4",
		"1: MOV v3.4, [v1+32].4",
		"1: MOV [%esp+44].4, v3.4",
		"1: MOV v3.4, [v1+36].4",
		"1: MOV [%esp+48].4, v3.4",
		"1: MOV [%esp+52].4, $7",
		"1: CALL $g+0 call, {stack=64}",
		"1: RET mask=0",
		NULL
	};
	static const char *const aggregate_parameter_ir[] = {
		"agg A0 size 12 align 4",
		"func $f global (blk A0 s0, i32 v1) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const aggregate_parameter_expected[] = {
		"0: MOV v1.4, [%ebp+8].4",
		"0: MOV [s0+0].4, v1.4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV [s0+4].4, v1.4",
		"0: MOV v1.4, [%ebp+16].4",
		"0: MOV [s0+8].4, v1.4",
		"0: MOV v0.4, [%ebp+20].4",
		"0: JMP b1",
		"1: RET mask=0",
		NULL
	};

	expect_function_with("call with aggregates", call_with_aggregates_ir, "f", 0, 0, call_with_aggregates_expected);
	expect_function_with("aggregate parameter", aggregate_parameter_ir, "f", 0, 0, aggregate_parameter_expected);
}

/* Checks lower struct result: an aggregate result goes through a hidden pointer that the callee pops: the callee copies and returns with ret 4, the caller puts the stack pointer back. */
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
		"0: MOV v2.4, [%ebp+8].4",
		"0: MOV v0.4, [%ebp+12].4",
		"0: JMP b1",
		"1: LEA v1.4, [s0+0].4",
		"1: MOV v3.4, [v1+0].4",
		"1: MOV [v2+0].4, v3.4",
		"1: MOV v3.4, [v1+4].4",
		"1: MOV [v2+4].4, v3.4",
		"1: MOV v3.4, [v1+8].4",
		"1: MOV [v2+8].4, v3.4",
		"1: MOV %eax.4, v2.4",
		"1: RET_POP $4",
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
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: MOV [%esp+0].4, v0.4",
		"1: CALL $g+0 call, {stack=16}",
		"1: SP_ADJUST $-4",
		"1: MOV %eax.4, $0",
		"1: RET mask=1",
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
		"0: MOV v1.4, [%ebp+8].4",
		"0: LEA v2.4, [s0+0].4",
		"0: LEA v3.4, [%ebp+12].4",
		"0: MOV [%esp+0].4, v2.4",
		"0: MOV [%esp+4].4, v3.4",
		"0: MOV [%esp+8].4, $40",
		"0: CALL $memcpy+0 call, {stack=16}",
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: MOV [%esp+0].4, v1.4",
		"1: MOV [%esp+4].4, v0.4",
		"1: MOV [%esp+8].4, $40",
		"1: CALL $memcpy+0 call, {stack=16}",
		"1: MOV %eax.4, v1.4",
		"1: RET_POP $4",
		NULL
	};

	expect_function_with("callee", callee_ir, "f", 0, 0, callee_expected);
	expect_function_with("caller", caller_ir, "f", 0, 0, caller_expected);
	expect_function_with("large aggregate by the library", large_aggregate_by_the_library_ir, "f", 0, 0, large_aggregate_by_the_library_expected);
}

/* Checks lower block memory: a block copy and fill: inline when small, by the library when large. */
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
	static const char *const memcpy_and_memset_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: JMP b1",
		"1: MOV v3.4, [v1+0].4",
		"1: MOV [v0+0].4, v3.4",
		"1: MOV v3.4, [v1+4].4",
		"1: MOV [v0+4].4, v3.4",
		"1: MOV v3.4, [v1+8].4",
		"1: MOV [v0+8].4, v3.4",
		"1: MOVZX v3.4, [v1+12].1",
		"1: MOV %edx.4, v3.4",
		"1: MOV [v0+12].1, %edx.1",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, v1.4",
		"1: MOV [%esp+8].4, $200",
		"1: CALL $memcpy+0 call, {stack=16}",
		"1: MOV [v0+0].4, $16843009",
		"1: MOV [v0+4].1, $1",
		"1: MOV v4.4, v2.4",
		"1: AND v4.4, $255",
		"1: IMUL3 v4.4, v4.4, $16843009",
		"1: MOV [v0+0].4, v4.4",
		"1: MOV [v0+4].2, v4.2",
		"1: MOV %edx.4, v4.4",
		"1: MOV [v0+6].1, %edx.1",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, $0",
		"1: MOV [%esp+8].4, $256",
		"1: CALL $memset+0 call, {stack=16}",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, v2.4",
		"1: MOV [%esp+8].4, $100",
		"1: CALL $memset+0 call, {stack=16}",
		"1: RET mask=0",
		NULL
	};
	static const char *const piece_boundaries_ir[] = {
		"func $f global (i32 v1, i32 v2, i32 v3) -> void {",
		"b0:",
		"  memcpy [v1], [v2] size 14 align 2",
		"  memcpy [v1], [v2] size 15 align 1",
		"  memcpy [v1], [v2] size 2 align 2",
		"  memcpy [v1], [v2] size 32 align 4",
		"  memcpy [v1], [v2] size 33 align 4",
		"  memset [v1], 255 size 4 align 4",
		"  memset [v1], 128 size 3 align 1",
		"  memset [v1], 7 size 2 align 2",
		"  memset [v1], v3 size 4 align 4",
		"  memset [v1], v3 size 3 align 1",
		"  memset [v1], v3 size 2 align 2",
		"  memset [v1], v3 size 1 align 1",
		"  memset [v1], v3 size 32 align 4",
		"  memset [v1], v3 size 33 align 4",
		"  ret",
		"}",
		NULL
	};
	static const char *const piece_boundaries_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: JMP b1",
		"1: MOV v3.4, [v1+0].4",
		"1: MOV [v0+0].4, v3.4",
		"1: MOV v3.4, [v1+4].4",
		"1: MOV [v0+4].4, v3.4",
		"1: MOV v3.4, [v1+8].4",
		"1: MOV [v0+8].4, v3.4",
		"1: MOVZX v3.4, [v1+12].2",
		"1: MOV [v0+12].2, v3.2",
		"1: MOV v4.4, [v1+0].4",
		"1: MOV [v0+0].4, v4.4",
		"1: MOV v4.4, [v1+4].4",
		"1: MOV [v0+4].4, v4.4",
		"1: MOV v4.4, [v1+8].4",
		"1: MOV [v0+8].4, v4.4",
		"1: MOVZX v4.4, [v1+12].2",
		"1: MOV [v0+12].2, v4.2",
		"1: MOVZX v4.4, [v1+14].1",
		"1: MOV %edx.4, v4.4",
		"1: MOV [v0+14].1, %edx.1",
		"1: MOVZX v5.4, [v1+0].2",
		"1: MOV [v0+0].2, v5.2",
		"1: MOV v6.4, [v1+0].4",
		"1: MOV [v0+0].4, v6.4",
		"1: MOV v6.4, [v1+4].4",
		"1: MOV [v0+4].4, v6.4",
		"1: MOV v6.4, [v1+8].4",
		"1: MOV [v0+8].4, v6.4",
		"1: MOV v6.4, [v1+12].4",
		"1: MOV [v0+12].4, v6.4",
		"1: MOV v6.4, [v1+16].4",
		"1: MOV [v0+16].4, v6.4",
		"1: MOV v6.4, [v1+20].4",
		"1: MOV [v0+20].4, v6.4",
		"1: MOV v6.4, [v1+24].4",
		"1: MOV [v0+24].4, v6.4",
		"1: MOV v6.4, [v1+28].4",
		"1: MOV [v0+28].4, v6.4",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, v1.4",
		"1: MOV [%esp+8].4, $33",
		"1: CALL $memcpy+0 call, {stack=16}",
		"1: MOV [v0+0].4, $-1",
		"1: MOV [v0+0].2, $-32640",
		"1: MOV [v0+2].1, $-128",
		"1: MOV [v0+0].2, $1799",
		"1: MOV v7.4, v2.4",
		"1: AND v7.4, $255",
		"1: IMUL3 v7.4, v7.4, $16843009",
		"1: MOV [v0+0].4, v7.4",
		"1: MOV v8.4, v2.4",
		"1: AND v8.4, $255",
		"1: IMUL3 v8.4, v8.4, $16843009",
		"1: MOV [v0+0].2, v8.2",
		"1: MOV %edx.4, v8.4",
		"1: MOV [v0+2].1, %edx.1",
		"1: MOV v9.4, v2.4",
		"1: AND v9.4, $255",
		"1: IMUL3 v9.4, v9.4, $16843009",
		"1: MOV [v0+0].2, v9.2",
		"1: MOV v10.4, v2.4",
		"1: AND v10.4, $255",
		"1: IMUL3 v10.4, v10.4, $16843009",
		"1: MOV %edx.4, v10.4",
		"1: MOV [v0+0].1, %edx.1",
		"1: MOV v11.4, v2.4",
		"1: AND v11.4, $255",
		"1: IMUL3 v11.4, v11.4, $16843009",
		"1: MOV [v0+0].4, v11.4",
		"1: MOV [v0+4].4, v11.4",
		"1: MOV [v0+8].4, v11.4",
		"1: MOV [v0+12].4, v11.4",
		"1: MOV [v0+16].4, v11.4",
		"1: MOV [v0+20].4, v11.4",
		"1: MOV [v0+24].4, v11.4",
		"1: MOV [v0+28].4, v11.4",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, v2.4",
		"1: MOV [%esp+8].4, $33",
		"1: CALL $memset+0 call, {stack=16}",
		"1: RET mask=0",
		NULL
	};

	expect_function_with("memcpy and memset", memcpy_and_memset_ir, "f", 0, 0, memcpy_and_memset_expected);
	expect_function_with("piece boundaries", piece_boundaries_ir, "f", 0, 0, piece_boundaries_expected);
}

/* Checks lower alloca and stack: a stack allocation and the save and restore of the stack position. */
static void
test_lower_alloca_and_stack(void)
{
	static const char *const alloca_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = alloca v1 align 16",
		"  v3 = alloca 40 align 8",
		"  v4 = stacksave",
		"  stackrestore v4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const alloca_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV v4.4, v0.4",
		"1: ADD v4.4, $15",
		"1: AND v4.4, $-16",
		"1: SUB %esp.4, v4.4",
		"1: ALLOCA_ADDR v1.4",
		"1: MOV v5.4, $40",
		"1: ADD v5.4, $15",
		"1: AND v5.4, $-16",
		"1: SUB %esp.4, v5.4",
		"1: ALLOCA_ADDR v2.4",
		"1: MOV v3.4, %esp.4",
		"1: MOV %esp.4, v3.4",
		"1: MOV %eax.4, v1.4",
		"1: RET mask=1",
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
		"0: MOV v2.4, [%ebp+8].4",
		"0: JMP b1",
		"1: LEA v3.4, [s0+0].4",
		"1: LEA v4.4, [s1+0].4",
		"1: LEA v6.4, [%ebp+12].4",
		"1: MOV [v3+0].4, v6.4",
		"1: MOV v7.4, [v3+0].4",
		"1: MOV v5.4, [v7+0].4",
		"1: ADD v7.4, $4",
		"1: MOV [v3+0].4, v7.4",
		"1: MOV v8.4, [v3+0].4",
		"1: MOV v0.4, [v8+0].4",
		"1: MOV v1.4, [v8+4].4",
		"1: ADD v8.4, $8",
		"1: MOV [v3+0].4, v8.4",
		"1: MOV v9.4, [v3+0].4",
		"1: MOV [v4+0].4, v9.4",
		"1: MOV %eax.4, v5.4",
		"1: RET mask=1",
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
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: LEA v1.4, [s1+0].4",
		"1: LEA v2.4, [%ebp+8].4",
		"1: MOV [v0+0].4, v2.4",
		"1: MOV v3.4, [v0+0].4",
		"1: MOV v4.4, [v3+0].4",
		"1: MOV [v1+0].4, v4.4",
		"1: MOV v4.4, [v3+4].4",
		"1: MOV [v1+4].4, v4.4",
		"1: MOV v4.4, [v3+8].4",
		"1: MOV [v1+8].4, v4.4",
		"1: ADD v3.4, $12",
		"1: MOV [v0+0].4, v3.4",
		"1: RET mask=0",
		NULL
	};

	expect_function_with("va", va_ir, "f", 0, 0, va_expected);
	expect_function_with("aggregate argument", aggregate_argument_ir, "f", 0, 0, aggregate_argument_expected);
}

/* Checks lower hard float moves: with the x87 a float or a double lives in a frame slot of eight bytes, and moves as words; a result comes back through fstp, and is dropped by fstp of the stack top. */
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
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV [s0+0].4, v0.4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV [s1+0].4, v1.4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: MOV [s1+4].4, v2.4",
		"0: JMP b1",
		"1: MOV [s2+0].4, $1069547520",
		"1: MOV [s3+0].4, $0",
		"1: MOV [s3+4].4, $1074003968",
		"1: MOV v3.4, [s1+0].4",
		"1: MOV [s4+0].4, v3.4",
		"1: MOV v4.4, [s1+4].4",
		"1: MOV [s4+4].4, v4.4",
		"1: MOV v5.4, [$g+0 pcrel].4",
		"1: MOV [s5+0].4, v5.4",
		"1: MOV v6.4, [s4+0].4",
		"1: MOV [$g+8 pcrel].4, v6.4",
		"1: MOV v7.4, [s4+4].4",
		"1: MOV [$g+12 pcrel].4, v7.4",
		"1: MOV v8.4, [s4+0].4",
		"1: MOV [%esp+0].4, v8.4",
		"1: MOV v9.4, [s4+4].4",
		"1: MOV [%esp+4].4, v9.4",
		"1: MOV v10.4, [s0+0].4",
		"1: MOV [%esp+8].4, v10.4",
		"1: CALL $h+0 call, {stack=16}",
		"1: FSTP [s6+0].8, $8",
		"1: CALL $g+0 call, {stack=0}",
		"1: FPOP",
		"1: MOV v11.4, [s1+0].4",
		"1: MOV [%esp+0].4, v11.4",
		"1: MOV v12.4, [s1+4].4",
		"1: MOV [%esp+4].4, v12.4",
		"1: CALL $h+0 call, {stack=16}",
		"1: FLD [s6+0].8, $8",
		"1: RET mask=0",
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
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV [s0+0].4, v0.4",
		"0: JMP b1",
		"1: FLD [s0+0].4, $4",
		"1: RET mask=0",
		NULL
	};

	expect_function_with("moves", moves_ir, "f", 0, 0, moves_expected);
	expect_function_with("float return", float_return_ir, "f", 0, 0, float_return_expected);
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
		"0: MOV v8.4, [%ebp+8].4",
		"0: MOV v0.4, [%ebp+12].4",
		"0: MOV v1.4, [%ebp+16].4",
		"0: JMP b1",
		"1: MOV v9.4, $1069547520",
		"1: MOV v2.4, $0",
		"1: MOV v3.4, $1074003968",
		"1: MOV v4.4, v0.4",
		"1: MOV v5.4, v1.4",
		"1: MOV v10.4, [$g+0 pcrel].4",
		"1: MOV [$g+8 pcrel].4, v4.4",
		"1: MOV [$g+12 pcrel].4, v5.4",
		"1: MOV [%esp+0].4, v4.4",
		"1: MOV [%esp+4].4, v5.4",
		"1: MOV [%esp+8].4, v8.4",
		"1: CALL $h+0 call, {stack=16}",
		"1: MOV v6.4, %eax.4",
		"1: MOV v7.4, %edx.4",
		"1: CALL $g+0 call, {stack=0}",
		"1: MOV v11.4, %eax.4",
		"1: MOV %eax.4, v6.4",
		"1: MOV %edx.4, v7.4",
		"1: RET mask=3",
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
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: JMP b1",
		"1: MOV %eax.4, v0.4",
		"1: MOV %edx.4, v1.4",
		"1: RET mask=3",
		NULL
	};

	expect_function_with("moves", moves_ir, "f", 1, 0, moves_expected);
	expect_function_with("double return", double_return_ir, "f", 1, 0, double_return_expected);
}

/* Checks lower runtime calls: the operations the machine lacks become calls before selection, and the selection only passes their arguments and results. */
static void
test_lower_runtime_calls(void)
{
	static const char *const wide_division_product_and_shift_ir[] = {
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
	static const char *const wide_division_product_and_shift_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: MOV v3.4, [%ebp+20].4",
		"0: JMP b1",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, v1.4",
		"1: MOV [%esp+8].4, v2.4",
		"1: MOV [%esp+12].4, v3.4",
		"1: CALL $__divdi3+0 call, {stack=16}",
		"1: MOV v4.4, %eax.4",
		"1: MOV v5.4, %edx.4",
		"1: MOV [%esp+0].4, v4.4",
		"1: MOV [%esp+4].4, v5.4",
		"1: MOV [%esp+8].4, v2.4",
		"1: MOV [%esp+12].4, v3.4",
		"1: CALL $__muldi3+0 call, {stack=16}",
		"1: MOV v6.4, %eax.4",
		"1: MOV v7.4, %edx.4",
		"1: MOV v12.4, v2.4",
		"1: MOV [%esp+0].4, v6.4",
		"1: MOV [%esp+4].4, v7.4",
		"1: MOV [%esp+8].4, v12.4",
		"1: CALL $__ashldi3+0 call, {stack=16}",
		"1: MOV v8.4, %eax.4",
		"1: MOV v9.4, %edx.4",
		"1: MOV [%esp+0].4, v8.4",
		"1: MOV [%esp+4].4, v9.4",
		"1: MOV [%esp+8].4, $10",
		"1: MOV [%esp+12].4, $0",
		"1: CALL $__udivdi3+0 call, {stack=16}",
		"1: MOV v10.4, %eax.4",
		"1: MOV v11.4, %edx.4",
		"1: MOV %eax.4, v10.4",
		"1: MOV %edx.4, v11.4",
		"1: RET mask=3",
		NULL
	};
	static const char *const software_double_addition_ir[] = {
		"func $f global (f64 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = fadd.f64 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const software_double_addition_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: MOV v3.4, [%ebp+20].4",
		"0: JMP b1",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, v1.4",
		"1: MOV [%esp+8].4, v2.4",
		"1: MOV [%esp+12].4, v3.4",
		"1: CALL $__adddf3+0 call, {stack=16}",
		"1: MOV v4.4, %eax.4",
		"1: MOV v5.4, %edx.4",
		"1: MOV %eax.4, v4.4",
		"1: MOV %edx.4, v5.4",
		"1: RET mask=3",
		NULL
	};

	expect_function_with("wide division, product and shift", wide_division_product_and_shift_ir, "f", 0, 1, wide_division_product_and_shift_expected);
	expect_function_with("software double addition", software_double_addition_ir, "f", 1, 1, software_double_addition_expected);
}

/* Checks lower constant address: an address that is a constant is moved into a register first. */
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
		"0: JMP b1",
		"1: MOV v1.4, $4096",
		"1: MOV v0.4, [v1+8].4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("constant", constant_ir, "f", 0, 0, constant_expected);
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
		"0: MOVZX v0.4, [%ebp+8].1",
		"0: MOVZX v1.4, [%ebp+12].2",
		"0: MOVZX v2.4, [%ebp+16].1",
		"0: JMP b1",
		"1: MOV v4.4, v0.4",
		"1: AND v4.4, $255",
		"1: MOV [%esp+0].4, v4.4",
		"1: MOVSX v5.4, v1.2",
		"1: MOV [%esp+4].4, v5.4",
		"1: MOV v6.4, v2.4",
		"1: SHL v6.4, $24",
		"1: SAR v6.4, $24",
		"1: MOV [%esp+8].4, v6.4",
		"1: MOV v7.4, $200",
		"1: MOV [%esp+12].4, v7.4",
		"1: CALL $g+0 call, {stack=16}",
		"1: MOV v3.4, %eax.4",
		"1: MOV v8.4, v3.4",
		"1: SHL v8.4, $24",
		"1: SAR v8.4, $24",
		"1: MOV %eax.4, v8.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const half_expected[] = {
		"0: MOVZX v0.4, [%ebp+8].2",
		"0: JMP b1",
		"1: MOV v1.4, v0.4",
		"1: AND v1.4, $65535",
		"1: MOV %eax.4, v1.4",
		"1: RET mask=1",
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
	static const char *const fence_ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  fence seq_cst",
		"  ret",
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
	static const char *const thread_ir[] = {
		"object $t size 4 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = load.i32 [$t+0] align 4",
		"  ret v1",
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
	static const char *const thread_vreg_ir[] = {
		"object $t size 4 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  v2 = load.i32 [v1+0] align 4",
		"  ret v2",
		"}",
		NULL
	};
	struct fixture fx;
	int status;

	/* The operations that are for a later selection say so. */
	expect_refusal("atomic", atomic_ir, "f", 0, "no lowering for the operation atomic.load");
	expect_refusal("fence", fence_ir, "f", 0, "no lowering for the operation fence");

	/* The operations that become calls say where the call comes from. */
	expect_refusal("64-bit division", division_ir, "f", 0, "divides 64-bit values by a call");
	expect_refusal("64-bit product", product_ir, "f", 0, "multiplies 64-bit values by a call");
	expect_refusal("64-bit variable shift", shift_ir, "f", 0, "variable count by a call");
	expect_refusal("software float addition", float_ir, "f", 1, "software floating point does fadd by a call");

	/* A thread-local object has no access sequence yet. */
	expect_refusal("thread-local", thread_ir, "f", 0, "thread-local");
	expect_refusal("thread-local address in a register", thread_vreg_ir, "f", 0, "thread-local");

	/* va_start in a function that does not take "..." is a mistake of the caller. */
	expect_refusal("va_start", start_ir, "f", 0, "not variadic");

	/* Position-independent code is for a later selection, whatever the function. */
	fixture_parse(&fx, atomic_ir, 0);
	if (fx.parsed) {
		fx.module.pic = 1;
		fx.ir = fixture_function(&fx, "f");
		cg_func_init(&fx.func, &fx.arena, "f");
		status = i386_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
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

/* The rows: one per opcode except the call, the returns, the widening multiply and the 64-bit compare-and-exchange, which are checked separately. */
static const struct info_row info_rows[] = {
	{ I386_MOV, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 1 },
	{ I386_MOVSX, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_MOVZX, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_LEA, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_ADD, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_ADC, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_SUB, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_SBB, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_AND, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_OR, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_XOR, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_CMP, CG_USE, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_TEST, CG_USE, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_IMUL2, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_IMUL3, CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_NEG, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_NOT, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_SHL, CG_USE | CG_DEF, CG_USE, 0, 0, I386_ECX, 0, 0, 0 },
	{ I386_SHR, CG_USE | CG_DEF, CG_USE, 0, 0, I386_ECX, 0, 0, 0 },
	{ I386_SAR, CG_USE | CG_DEF, CG_USE, 0, 0, I386_ECX, 0, 0, 0 },
	{ I386_SHLD, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_SHRD, CG_USE | CG_DEF, CG_USE, 0, 0, 0, 0, 0, 0 },
	{ I386_CLTD, CG_DEF, CG_USE, 0, I386_EDX, I386_EAX, 0, 0, 0 },
	{ I386_IDIV, CG_USE | CG_DEF, CG_USE | CG_DEF, CG_USE, I386_EAX, I386_EDX, 0, 0, 0 },
	{ I386_DIV, CG_USE | CG_DEF, CG_USE | CG_DEF, CG_USE, I386_EAX, I386_EDX, 0, 0, 0 },
	{ I386_SETCC, CG_DEF, 0, 0, I386_EAX, 0, 0, 0, 0 },
	{ I386_JCC, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ I386_JMP, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ I386_JMP_TABLE, CG_USE, 0, 0, 0, 0, 0, 1, 0 },
	{ I386_JT_TARGET, 0, 0, 0, 0, 0, 0, 1, 0 },
	{ I386_PUSH, CG_USE, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_POP, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_ALLOCA_ADDR, CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_SP_ADJUST, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FLD, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FSTP, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FILD, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FISTP, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FARITH, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FCHS, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FUCOMPP, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FNSTSW_AX, CG_DEF, 0, 0, I386_EAX, 0, 0, 0, 0 },
	{ I386_SAHF, CG_USE, 0, 0, I386_EAX, 0, 0, 0, 0 },
	{ I386_FUCOMIP, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FPOP, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FNSTCW, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_FLDCW, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_GOT_BASE, CG_DEF, 0, 0, I386_EBX, 0, 0, 0, 0 },
	{ I386_XCHG, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_LOCK_XADD, CG_USE | CG_DEF, 0, 0, 0, 0, 0, 0, 0 },
	{ I386_LOCK_CMPXCHG, CG_USE | CG_DEF, CG_USE, 0, I386_EAX, 0, 0, 0, 0 },
	{ I386_LOCK_ARITH, 0, CG_USE, 0, 0, 0, 0, 0, 0 }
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
	unsigned char seen[I386_OP_LIMIT];
	struct cg_operand_info info;
	struct cg_inst inst;
	unsigned long failures_before;
	unsigned row;
	unsigned opcode;

	memset(seen, 0, sizeof(seen));

	/* The names table must be in the order of the opcodes. */
	CHECK_STR(opcode_names[I386_MOV], "MOV");
	CHECK_STR(opcode_names[I386_JMP_TABLE], "JMP_TABLE");
	CHECK_STR(opcode_names[I386_SP_ADJUST], "SP_ADJUST");
	CHECK_STR(opcode_names[I386_LOCK_ARITH], "LOCK_ARITH");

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

	/* The five that are not in the table are checked below. */
	seen[I386_MUL1]++;
	seen[I386_CALL]++;
	seen[I386_RET]++;
	seen[I386_RET_POP]++;
	seen[I386_LOCK_CMPXCHG8B]++;

	/* Every opcode has exactly one description. */
	for (opcode = 1;
	     opcode < I386_OP_LIMIT;
	     opcode++) {
		if (seen[opcode] != 1)
			printf("  opcode %s is described %u times\n", opcode_names[opcode], (unsigned)seen[opcode]);

		CHECK_U64(seen[opcode], 1);
	}

	/* A move is a copy only between two full-width registers: a move of a byte or a half, to or from memory, or of a constant is no copy. */
	inst = make_register_inst(I386_MOV);
	inst.operand_count = 2;
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 1);

	inst.op[1] = cg_opd_mem(CG_VREG_BASE + 1, CG_REG_NONE, 1, 0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	inst.op[1] = cg_opd_imm(5, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	inst.op[1] = cg_opd_reg(CG_VREG_BASE + 1, 2);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 1);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE + 1, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_copy, 0);

	/* A shift by an immediate fixes no register. */
	inst = make_register_inst(I386_SHL);
	inst.operand_count = 2;
	inst.op[1] = cg_opd_imm(3, 1);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.fixed[1], CG_REG_NONE);

	/* A call destroys the caller-saved registers, leaves its result in eax and edx, and reads no register of its own: every argument is on the stack. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = I386_CALL;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_sym(3, 0, CG_REF_CALL);
	inst.op[1] = cg_opd_imm(16, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_call, 1);
	CHECK_U64(info.is_terminator, 0);
	CHECK_U64(list_length(info.implicit_uses), 0);
	CHECK_U64(list_length(info.implicit_defs), 2);
	CHECK(list_has(info.implicit_defs, I386_EAX));
	CHECK(list_has(info.implicit_defs, I386_EDX));
	CHECK_U64(list_length(info.clobbers), 3);
	CHECK(list_has(info.clobbers, I386_EAX));
	CHECK(list_has(info.clobbers, I386_ECX));
	CHECK(list_has(info.clobbers, I386_EDX));
	CHECK(!list_has(info.clobbers, I386_EBX));
	CHECK(!list_has(info.clobbers, I386_ESI));
	CHECK(!list_has(info.clobbers, I386_EDI));
	CHECK(!list_has(info.clobbers, I386_EBP));
	CHECK(!list_has(info.clobbers, I386_ESP));

	/* A call through a register reads it. */
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], CG_USE);

	/* A return reads the result registers its mask names, and is a terminator. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = I386_RET;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_imm(3, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_terminator, 1);
	CHECK_U64(list_length(info.implicit_uses), 2);
	CHECK(list_has(info.implicit_uses, I386_EAX));
	CHECK(list_has(info.implicit_uses, I386_EDX));

	inst.op[0] = cg_opd_imm(1, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 1);
	CHECK(list_has(info.implicit_uses, I386_EAX));

	inst.op[0] = cg_opd_imm(2, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 1);
	CHECK(list_has(info.implicit_uses, I386_EDX));

	inst.op[0] = cg_opd_imm(0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 0);

	/* The return that pops the hidden pointer reads the result's address in eax. */
	inst.opcode = I386_RET_POP;
	inst.op[0] = cg_opd_imm(4, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.is_terminator, 1);
	CHECK_U64(list_length(info.implicit_uses), 1);
	CHECK(list_has(info.implicit_uses, I386_EAX));

	/* The widening multiply reads its factor and eax, and writes edx:eax. */
	inst = make_register_inst(I386_MUL1);
	inst.operand_count = 1;
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], CG_USE);
	CHECK_U64(list_length(info.implicit_uses), 1);
	CHECK(list_has(info.implicit_uses, I386_EAX));
	CHECK_U64(list_length(info.implicit_defs), 2);
	CHECK(list_has(info.implicit_defs, I386_EAX));
	CHECK(list_has(info.implicit_defs, I386_EDX));

	/* The 64-bit compare-and-exchange reads edx:eax and ecx:ebx, and writes edx:eax. */
	inst = make_register_inst(I386_LOCK_CMPXCHG8B);
	inst.operand_count = 1;
	inst.op[0] = cg_opd_mem(CG_VREG_BASE, CG_REG_NONE, 1, 0, 8);
	ask_operand_info(&inst, &info);
	CHECK_U64(list_length(info.implicit_uses), 4);
	CHECK(list_has(info.implicit_uses, I386_EAX));
	CHECK(list_has(info.implicit_uses, I386_EDX));
	CHECK(list_has(info.implicit_uses, I386_EBX));
	CHECK(list_has(info.implicit_uses, I386_ECX));
	CHECK_U64(list_length(info.implicit_defs), 2);
	CHECK(list_has(info.implicit_defs, I386_EAX));
	CHECK(list_has(info.implicit_defs, I386_EDX));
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
	inst.opcode = I386_JCC;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_imm(I386_CC_NE, 4);
	inst.op[1] = cg_opd_block(7);
	i386_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 7);

	zc_vec_truncate(&succs, 0);
	inst.opcode = I386_JMP;
	inst.operand_count = 1;
	inst.op[0] = cg_opd_block(9);
	i386_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 9);

	zc_vec_truncate(&succs, 0);
	inst.opcode = I386_JT_TARGET;
	inst.op[0] = cg_opd_block(4);
	i386_successors(&inst, &succs);
	CHECK_U64(succs.count, 1);
	item = zc_vec_at(&succs, 0);
	CHECK_U64(*item, 4);

	/* The jump that reads a table index and the returns name nothing themselves. */
	zc_vec_truncate(&succs, 0);
	inst.opcode = I386_JMP_TABLE;
	i386_successors(&inst, &succs);
	CHECK_U64(succs.count, 0);
	inst.opcode = I386_RET;
	i386_successors(&inst, &succs);
	CHECK_U64(succs.count, 0);
	inst.opcode = I386_RET_POP;
	i386_successors(&inst, &succs);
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
	static const cg_reg plain_allocatable[4] = { I386_EAX, I386_ECX, I386_EDX, I386_EBX };
	static const cg_reg pic_allocatable[3] = { I386_EAX, I386_ECX, I386_EDX };
	static const cg_reg scratch[2] = { I386_ESI, I386_EDI };
	const struct cg_target_ops *ops;
	uint64_t callee_saved;

	callee_saved = ((uint64_t)1 << I386_EBX) | ((uint64_t)1 << I386_ESI) | ((uint64_t)1 << I386_EDI);

	/* The plain table: one class of four allocatable registers, two scratch registers, and the three that a call preserves. */
	ops = &i386_cg_target_ops;
	CHECK(ops->target == &zc_target_i386);
	CHECK_U64(ops->class_count, 1);
	CHECK_STR(ops->classes[0].name, "gpr");
	CHECK_U64(ops->classes[0].spill_size, 4);
	CHECK_U64(ops->classes[0].callee_saved, callee_saved);
	check_register_list("allocatable", ops->classes[0].allocatable, plain_allocatable, 4);
	check_register_list("scratch", ops->classes[0].scratch, scratch, 2);
	CHECK(ops->lower_function == i386_lower_function);
	CHECK(ops->operand_info == i386_operand_info);
	CHECK(ops->successors == i386_successors);
	CHECK(ops->spill_code == i386_spill_code);
	CHECK(ops->finish_frame == i386_finish_frame);
	CHECK(ops->emit_body == i386_emit_body);
	CHECK(ops->register_name == i386_register_name);

	/* The position-independent table is the same without ebx to allocate. */
	ops = &i386_cg_target_ops_pic;
	CHECK(ops->target == &zc_target_i386);
	CHECK_U64(ops->class_count, 1);
	CHECK_STR(ops->classes[0].name, "gpr");
	CHECK_U64(ops->classes[0].spill_size, 4);
	CHECK_U64(ops->classes[0].callee_saved, callee_saved);
	check_register_list("pic allocatable", ops->classes[0].allocatable, pic_allocatable, 3);
	check_register_list("pic scratch", ops->classes[0].scratch, scratch, 2);
	CHECK(ops->lower_function == i386_lower_function);

	/* The module that asks for the code generator of its target gets the plain table, and the one with the flag set the other. */
	CHECK(cg_target_ops_for(ZC_ARCH_I386) == &i386_cg_target_ops);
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
			}
		}
	}

	/* Succeeded: how many. */
	return count;
}

/* Checks lower allocates with target tables: the machine function is accepted by the allocator under both tables. */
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
	static const char *const leaf_ir[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = mul.i32 v1, v2",
		"  v4 = shl.i32 v3, 7",
		"  v5 = icmp.ult.i32 v4, v2",
		"  cbr v5, b1, b2",
		"b1:",
		"  ret v4",
		"b2:",
		"  ret v3",
		"}",
		NULL
	};
	struct fixture fx;
	int status;

	/* A value that lives across a call must be in ebx, the one callee-saved register that is allocatable, and no virtual register is left. */
	fixture_parse(&fx, call_ir, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		status = cg_allocate(&fx.func, &i386_cg_target_ops, 0, &fx.diag);
		CHECK_I64(status, 0);
		status = cg_verify(&fx.func, &i386_cg_target_ops, 1, &fx.diag);
		CHECK_I64(status, 0);
		CHECK_U64(count_virtual_registers(&fx.func), 0);
		CHECK_U64(fx.func.has_calls, 1);
		CHECK_U64(fx.func.used_callee_saved, (uint64_t)1 << I386_EBX);
	}

	fixture_close(&fx);

	/* A leaf function fits in the three registers of the table without ebx, which never uses it. */
	fixture_parse(&fx, leaf_ir, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		status = cg_allocate(&fx.func, &i386_cg_target_ops_pic, 0, &fx.diag);
		CHECK_I64(status, 0);
		status = cg_verify(&fx.func, &i386_cg_target_ops_pic, 1, &fx.diag);
		CHECK_I64(status, 0);
		CHECK_U64(count_virtual_registers(&fx.func), 0);
		CHECK_U64(fx.func.used_callee_saved & ((uint64_t)1 << I386_EBX), 0);
	}

	fixture_close(&fx);
}

/* Checks every ir opcode covered: every IR operation but the ones named here has a lowering test. */
static void
test_every_ir_opcode_covered(void)
{
	unsigned op;
	int excluded;

	/* The thread-local address, the atomics and the fence are for a later selection, and the floating operations are lowered by the x87 and software-float code, which is tested apart. */
	for (op = 0;
	     op <= IR_UNREACHABLE;
	     op++) {
		excluded = 0;
		switch ((enum ir_op)op) {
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
		case IR_ATOMIC_LOAD:
		case IR_ATOMIC_STORE:
		case IR_ATOMIC_RMW:
		case IR_CMPXCHG:
		case IR_FENCE:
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
 * A small machine that runs the MIR of a lowered function before allocation.
 *
 * Its instructions follow the Intel manual, not the selection: the flags an
 * addition, a subtraction with borrow or a negation leaves, what a double
 * shift moves, which part of a register a byte or a half write changes, and
 * how a condition reads the flags.  The tests below run the lowered form of
 * an IR function on many inputs and compare the result with what C computes
 * for the same operation, which is the check that the sequences of the
 * selection (carry chains, double shifts, comparisons by borrow, the
 * extensions) mean what the IR says.
 *
 * Values referenced: [SDM2] Vol.2 ADD, ADC, SUB, SBB, CMP, NEG, SHLD, SHRD, SETcc, CDQ, IDIV, DIV;
 * [SDM1] Vol.1 appendix B "EFLAGS Condition Codes".
 */

/* How many functions and how many runs of them the semantic tests have made; main reports them and checks that they ran. */
static unsigned long semantic_functions;
static unsigned long semantic_runs;

/* The state of the machine: registers by register number, the arithmetic flags, and a small memory the stack arguments are put in. */
struct machine {
	uint32_t reg[1024];
	unsigned carry;
	unsigned zero;
	unsigned sign;
	unsigned overflow;
	unsigned char memory[8192];
	int failed;
};

/* The address the frame pointer holds while a function runs; the arguments are above it. */
#define MACHINE_FRAME	4096U

/* Reads one operand of an instruction as an unsigned value of the operand's width. */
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

	/* Memory is little endian, at the sum of the base and the displacement. */
	if (operand->kind != CG_OPD_MEM || operand->u.mem.slot >= 0 || operand->u.mem.symbol != 0) {
		machine->failed = 1;
		return 0;
	}

	address = (uint32_t)operand->u.mem.disp;
	if (operand->u.mem.base != CG_REG_NONE)
		address += machine->reg[operand->u.mem.base];

	if (address + operand->size > sizeof(machine->memory)) {
		machine->failed = 1;
		return 0;
	}

	value = 0;
	for (number = 0;
	     number < operand->size;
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
	if (operand->kind != CG_OPD_MEM || operand->u.mem.slot >= 0 || operand->u.mem.symbol != 0) {
		machine->failed = 1;
		return;
	}

	address = (uint32_t)operand->u.mem.disp;
	if (operand->u.mem.base != CG_REG_NONE)
		address += machine->reg[operand->u.mem.base];

	if (address + operand->size > sizeof(machine->memory)) {
		machine->failed = 1;
		return;
	}

	for (number = 0;
	     number < operand->size;
	     number++)
		machine->memory[address + number] = (unsigned char)(value >> (8 * number));
}

/* Tells whether a condition code holds for the flags. */
static int
machine_condition(
	const struct machine *machine,
	unsigned condition)
{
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

	case I386_CC_L:
		return machine->sign != machine->overflow;

	case I386_CC_GE:
		return machine->sign == machine->overflow;

	case I386_CC_LE:
		return machine->zero != 0 || machine->sign != machine->overflow;

	case I386_CC_G:
		return machine->zero == 0 && machine->sign == machine->overflow;

	default:
		return -1;
	}
}

/* Sets the zero and sign flags from a 32-bit result. */
static void
machine_result_flags(
	struct machine *machine,
	uint32_t result)
{
	/* The zero flag says the result is zero, the sign flag that its top bit is set. */
	machine->zero = 0;
	if (result == 0)
		machine->zero = 1;

	machine->sign = (result >> 31) & 1U;
}

/* Does one addition or subtraction with an optional carry in, and sets the four flags as the manual says. */
static uint32_t
machine_add_sub(
	struct machine *machine,
	int subtract,
	uint32_t left,
	uint32_t right,
	unsigned carry_in)
{
	uint64_t wide;
	uint32_t result;

	/* The sum with its carry out, or the difference with its borrow out. */
	if (subtract) {
		wide = (uint64_t)left - (uint64_t)right - (uint64_t)carry_in;
		result = (uint32_t)wide;
		machine->carry = (unsigned)((wide >> 32) & 1U);
		machine->overflow = (((left ^ right) & (left ^ result)) >> 31) & 1U;
	} else {
		wide = (uint64_t)left + (uint64_t)right + (uint64_t)carry_in;
		result = (uint32_t)wide;
		machine->carry = (unsigned)((wide >> 32) & 1U);
		machine->overflow = (((left ^ result) & (right ^ result)) >> 31) & 1U;
	}

	machine_result_flags(machine, result);

	/* Succeeded: the 32-bit result. */
	return result;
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
	uint32_t count;
	uint64_t wide;
	int64_t signed_wide;
	unsigned carry_in;
	int subtract;
	int condition;

	*jumped = 0;

	/* Runs the instruction by its opcode. */
	switch (inst->opcode) {
	case I386_MOV:
		machine_write(machine, &inst->op[0], machine_read(machine, &inst->op[1]));
		break;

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

	case I386_ADD:
	case I386_ADC:
	case I386_SUB:
	case I386_SBB:
	case I386_CMP:
		left = machine_read(machine, &inst->op[0]);
		right = machine_read(machine, &inst->op[1]);
		/* A subtraction, a subtraction with borrow and a compare subtract; the "with carry" forms add the carry flag in. */
		subtract = 0;
		if (inst->opcode == I386_SUB || inst->opcode == I386_SBB || inst->opcode == I386_CMP)
			subtract = 1;

		carry_in = 0;
		if (inst->opcode == I386_ADC || inst->opcode == I386_SBB)
			carry_in = machine->carry;

		result = machine_add_sub(machine, subtract, left, right, carry_in);
		if (inst->opcode != I386_CMP)
			machine_write(machine, &inst->op[0], result);
		break;

	case I386_AND:
	case I386_OR:
	case I386_XOR:
	case I386_TEST:
		left = machine_read(machine, &inst->op[0]);
		right = machine_read(machine, &inst->op[1]);
		if (inst->opcode == I386_OR)
			result = left | right;
		else if (inst->opcode == I386_XOR)
			result = left ^ right;
		else
			result = left & right;

		machine->carry = 0;
		machine->overflow = 0;
		machine_result_flags(machine, result);
		if (inst->opcode != I386_TEST)
			machine_write(machine, &inst->op[0], result);
		break;

	case I386_NEG:
		left = machine_read(machine, &inst->op[0]);
		result = machine_add_sub(machine, 1, 0, left, 0);
		machine_write(machine, &inst->op[0], result);
		break;

	case I386_NOT:
		machine_write(machine, &inst->op[0], ~machine_read(machine, &inst->op[0]));
		break;

	case I386_IMUL2:
		wide = (uint64_t)machine_read(machine, &inst->op[0]) * (uint64_t)machine_read(machine, &inst->op[1]);
		machine_write(machine, &inst->op[0], (uint32_t)wide);
		break;

	case I386_IMUL3:
		wide = (uint64_t)machine_read(machine, &inst->op[1]) * (uint64_t)machine_read(machine, &inst->op[2]);
		machine_write(machine, &inst->op[0], (uint32_t)wide);
		break;

	case I386_SHL:
	case I386_SHR:
	case I386_SAR:
		left = machine_read(machine, &inst->op[0]);
		count = machine_read(machine, &inst->op[1]) & 31U;
		if (inst->opcode == I386_SHL)
			result = left << count;
		else if (inst->opcode == I386_SHR)
			result = left >> count;
		else
			result = (uint32_t)((int32_t)left >> count);

		machine_write(machine, &inst->op[0], result);
		break;

	case I386_SHLD:
		left = machine_read(machine, &inst->op[0]);
		right = machine_read(machine, &inst->op[1]);
		count = machine_read(machine, &inst->op[2]) & 31U;
		result = left;
		if (count != 0)
			result = (left << count) | (right >> (32 - count));

		machine_write(machine, &inst->op[0], result);
		break;

	case I386_SHRD:
		left = machine_read(machine, &inst->op[0]);
		right = machine_read(machine, &inst->op[1]);
		count = machine_read(machine, &inst->op[2]) & 31U;
		result = left;
		if (count != 0)
			result = (left >> count) | (right << (32 - count));

		machine_write(machine, &inst->op[0], result);
		break;

	case I386_CLTD:
		result = 0;
		if ((machine->reg[I386_EAX] & 0x80000000U) != 0)
			result = 0xffffffffU;

		machine->reg[I386_EDX] = result;
		break;

	case I386_IDIV:
		signed_wide = (int64_t)(((uint64_t)machine->reg[I386_EDX] << 32) | machine->reg[I386_EAX]);
		right = machine_read(machine, &inst->op[2]);
		machine->reg[I386_EAX] = (uint32_t)(int32_t)(signed_wide / (int32_t)right);
		machine->reg[I386_EDX] = (uint32_t)(int32_t)(signed_wide % (int32_t)right);
		break;

	case I386_DIV:
		wide = ((uint64_t)machine->reg[I386_EDX] << 32) | machine->reg[I386_EAX];
		right = machine_read(machine, &inst->op[2]);
		machine->reg[I386_EAX] = (uint32_t)(wide / right);
		machine->reg[I386_EDX] = (uint32_t)(wide % right);
		break;

	case I386_SETCC:
		condition = machine_condition(machine, (unsigned)inst->op[1].u.imm);
		if (condition < 0)
			machine->failed = 1;

		machine_write(machine, &inst->op[0], (uint32_t)(condition > 0));
		break;

	case I386_JCC:
		condition = machine_condition(machine, (unsigned)inst->op[0].u.imm);
		if (condition < 0)
			machine->failed = 1;

		if (condition > 0) {
			*next_block = inst->op[1].u.block;
			*jumped = 1;
		}
		break;

	case I386_JMP:
		*next_block = inst->op[0].u.block;
		*jumped = 1;
		break;

	case I386_RET:
		return 0;

	default:
		machine->failed = 1;
		break;
	}

	/* Succeeded: the next instruction. */
	return 1;
}

/* Runs a lowered function on the argument words and returns edx:eax, or sets the failure. */
static uint64_t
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

	/* Starts with every register zero, the frame pointer in the memory and the arguments above the return address. */
	memset(machine, 0, sizeof(*machine));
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
	while (going && !machine->failed && steps < 100000) {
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

	if (steps >= 100000)
		machine->failed = 1;

	/* Succeeded: the result registers. */
	return ((uint64_t)machine->reg[I386_EDX] << 32) | machine->reg[I386_EAX];
}

/* One 64-bit input value, written as its two halves so that the table holds no 64-bit constant. */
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
};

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

/* Computes what the IR operation of a spec means on two inputs, as C does: 1 with the result, or 0 for an input the operation traps on. */
static int
sim_reference(
	const struct sim_spec *spec,
	uint64_t a,
	uint64_t b,
	uint64_t *result)
{
	uint64_t mask;
	uint64_t ua;
	uint64_t ub;
	int64_t sa;
	int64_t sb;
	unsigned count;
	int truth;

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
	const struct sim_spec *spec,
	uint64_t constant)
{
	static const char *const condition_words[10] = {
		"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"
	};
	const char *name;
	unsigned bits;

	name = spec->name;
	bits = spec->bits;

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
		zc_buf_printf(text, "func $f global (i%u v1) -> i32 {\nb0:\n  v2 = icmp.%s.i%u v1, 0x%08lx%08lx\n  ret v2\n}\n", bits, condition_words[spec->cond], bits, (unsigned long)((constant & sim_mask(bits)) >> 32), (unsigned long)((constant & sim_mask(bits)) & 0xffffffffU));
		break;

	case SIM_COMPARE_FIRST:
		zc_buf_printf(text, "func $f global (i%u v1) -> i32 {\nb0:\n  v2 = icmp.%s.i%u 0x%08lx%08lx, v1\n  ret v2\n}\n", bits, condition_words[spec->cond], bits, (unsigned long)((constant & sim_mask(bits)) >> 32), (unsigned long)((constant & sim_mask(bits)) & 0xffffffffU));
		break;

	default:
		zc_buf_printf(text, "func $f global (i%u v1) -> i%u {\nb0:\n  v2 = %s.i%u.i%u v1\n  ret v2\n}\n", bits, spec->to_bits, name, spec->to_bits, bits);
		break;
	}

	zc_buf_putc(text, 0);
}

/* Returns the number of the next pseudo-random value of a generator that is a pure function of its state. */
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

/* Fills the argument words of one input: a 64-bit value is two words, a narrower one is one word whose upper bits are junk. */
static unsigned
sim_arguments(
	uint32_t *words,
	unsigned bits,
	uint64_t value,
	uint64_t *state)
{
	uint32_t junk;

	/* A 64-bit value is its two halves, low first. */
	if (bits == 64) {
		words[0] = (uint32_t)value;
		words[1] = (uint32_t)(value >> 32);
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

/* Runs one spec on many inputs and compares every result with the reference; the description names the function in a failure. */
static void
sim_run_spec(
	const struct sim_spec *spec,
	uint64_t constant)
{
	struct fixture fx;
	struct machine machine;
	struct zc_buf text;
	uint32_t words[4];
	uint64_t state;
	uint64_t a;
	uint64_t b;
	uint64_t expected;
	uint64_t actual;
	uint64_t result_mask;
	unsigned result_bits;
	unsigned count;
	unsigned first;
	unsigned second;
	unsigned input;
	unsigned total;
	unsigned long failures_before;
	int two_inputs;
	int valid;
	const char *lines[2];
	char text_a[20];
	char text_b[20];
	char text_c[20];
	char text_got[20];
	char text_want[20];

	/* The function's text, as the module reads it. */
	zc_buf_init(&text);
	sim_build(&text, spec, constant);
	lines[0] = (const char *)text.data;
	lines[1] = NULL;
	fixture_parse(&fx, lines, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	/* The width of the result: a comparison is an int and a conversion has its own width. */
	result_bits = spec->bits;
	if (spec->kind == SIM_COMPARE || spec->kind == SIM_COMPARE_BRANCH || spec->kind == SIM_COMPARE_CONSTANT || spec->kind == SIM_COMPARE_FIRST)
		result_bits = 32;
	else if (spec->kind == SIM_CONVERT)
		result_bits = spec->to_bits;

	result_mask = sim_mask(result_bits);

	/* Whether the function takes a second operand. */
	two_inputs = 0;
	if (spec->kind == SIM_BINARY || spec->kind == SIM_COMPARE || spec->kind == SIM_COMPARE_BRANCH)
		two_inputs = 1;

	semantic_functions++;
	failures_before = check_failures;
	state = ((uint64_t)0x9e3779b9UL << 32) | (uint64_t)0x7f4a7c15UL;
	total = (unsigned)(sizeof(sample_values) / sizeof(sample_values[0]));

	/* Runs every pair of sample values and then some pseudo-random ones. */
	for (input = 0;
	     fx.lowered && input < total * total + 64 && check_failures == failures_before;
	     input++) {
		if (input < total * total) {
			a = sample_value(&sample_values[input / total]);
			b = sample_value(&sample_values[input % total]);
		} else {
			a = sim_random(&state);
			b = sim_random(&state);
		}

		/* A one-operand function runs once per value of the first operand. */
		if (!two_inputs && input < total * total && (input % total) != 0)
			continue;

		/* The constant of a comparison with a constant is the second or the first operand of the reference. */
		if (spec->kind == SIM_COMPARE_CONSTANT)
			b = constant;

		valid = 1;
		if (spec->kind == SIM_COMPARE_FIRST) {
			valid = sim_reference(spec, constant, a, &expected);
		} else {
			valid = sim_reference(spec, a, b, &expected);
		}

		if (!valid)
			continue;

		/* The arguments as the caller leaves them on the stack. */
		count = sim_arguments(words, spec->bits, a, &state);
		first = count;
		if (two_inputs)
			count += sim_arguments(words + first, spec->bits, b, &state);

		second = count;
		actual = machine_run(&machine, &fx.func, words, second);
		semantic_runs++;
		if (machine.failed) {
			printf("  the machine failed on %s.i%u (kind %d), inputs %s %s\n", spec->name, spec->bits, (int)spec->kind, sim_text(text_a, a), sim_text(text_b, b));
			CHECK(0);
			break;
		}

		/* The result registers, cut to the width of the result. */
		actual &= result_mask;
		if (actual != expected) {
			printf("  %s.i%u (kind %d, cond %d, count %u, constant %s): inputs %s %s: got %s, expected %s\n",
			       spec->name, spec->bits, (int)spec->kind, (int)spec->cond, spec->count, sim_text(text_c, constant),
			       sim_text(text_a, a), sim_text(text_b, b), sim_text(text_got, actual), sim_text(text_want, expected));
			CHECK(actual == expected);
		}
	}

	fixture_close(&fx);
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
		sim_run_spec(&spec, 0);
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
			sim_run_spec(&spec, 0);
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
		sim_run_spec(&spec, 0);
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
			sim_run_spec(&spec, 0);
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
		sim_run_spec(&spec, 0);
		spec.kind = SIM_COMPARE_BRANCH;
		sim_run_spec(&spec, 0);
		for (number = 0;
		     number < 5;
		     number++) {
			spec.kind = SIM_COMPARE_CONSTANT;
			sim_run_spec(&spec, sample_value(&constants[number]));
			spec.kind = SIM_COMPARE_FIRST;
			sim_run_spec(&spec, sample_value(&constants[number]));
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
	sim_run_spec(&spec, 0);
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

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_lower_integer_binary();
	test_lower_multiply();
	test_lower_division();
	test_lower_shift();
	test_lower_icmp();
	test_lower_branch_on_value();
	test_lower_conversions();
	test_lower_load_store_sizes();
	test_lower_globals();
	test_lower_calls();
	test_lower_narrow_extensions();
	test_lower_integer_pair_arithmetic();
	test_lower_integer_pair_logic();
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
	test_operand_info_every_opcode();
	test_successors();
	test_register_classes();
	test_lower_allocates_with_target_tables();
	test_pair_semantics();
	test_word_semantics();
	test_every_ir_opcode_covered();

	/* The semantic tests must have run the functions they build, on enough inputs. */
	printf("  semantic tests: %lu functions, %lu runs\n", semantic_functions, semantic_runs);
	CHECK(semantic_functions > 800);
	CHECK(semantic_runs > 150000);

	/* Prints the summary line the test runner reads. */
	status = check_report("test_i386_isel");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
