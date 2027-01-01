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
	"XCHG", "LOCK_XADD", "LOCK_CMPXCHG", "LOCK_CMPXCHG8B", "LOCK_ARITH",
	"ATOMIC8",
	"UD2", "ASM"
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

	/* The operation of a locked read-modify-write is named by the opcode of the ordinary instruction. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == I386_LOCK_ARITH && position == 2) {
		zc_buf_puts(out, opcode_names[operand->u.imm]);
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
		/* The word at %gs:0 is a thread-local reference that names no symbol. */
		if (operand->u.mem.slot < 0 && operand->u.mem.symbol == 0 && operand->u.mem.ref == CG_REF_TLS_LE) {
			zc_buf_printf(out, "[gs:%ld].%u", (long)operand->u.mem.disp, operand->size);
			break;
		}

		/* The target of the call that finds a thread-local block is a memory operand that names no symbol. */
		if (operand->u.mem.slot < 0 && operand->u.mem.symbol == 0 && operand->u.mem.ref == CG_REF_TLS_GD) {
			zc_buf_printf(out, "[tls_get_addr].%u", operand->size);
			break;
		}

		zc_buf_putc(out, '[');
		if (operand->u.mem.slot >= 0) {
			zc_buf_printf(out, "s%ld", (long)operand->u.mem.slot);
		} else if (operand->u.mem.symbol != 0) {
			symbol = ir_symbol_at(module, operand->u.mem.symbol - 1);
			zc_buf_printf(out, "$%s", symbol->name);

			/* A symbol with a base register is reached from that register (the table's start in position-independent code). */
			if (operand->u.mem.base != CG_REG_NONE) {
				zc_buf_putc(out, '+');
				print_register(out, operand->u.mem.base);
			}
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
			else if (operand->u.mem.ref == CG_REF_TLS_LE)
				reference = "tls_le";
			else if (operand->u.mem.ref == CG_REF_TLS_IE)
				reference = "tls_ie";
			else if (operand->u.mem.ref == CG_REF_TLS_GD)
				reference = "tls_gd";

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

/* Whether the modules the fixtures parse are position independent, and whether they may go into a shared object. */
static int fixture_pic;
static int fixture_shared;

/* The level of the instruction set of the modules the fixtures parse: 0 is the target's default (the 386), 4 the 486, 5 the 586 and 6 the 686. */
static unsigned fixture_level;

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
	fx->module.pic = fixture_pic;
	fx->module.may_be_shared = fixture_shared;

	/* A module of a newer CPU has the instructions of the older ones and its own; the target's default is the 386, which has none of them. */
	if (fixture_level >= 4)
		fx->module.features |= ZC_FEAT_X86_486;

	if (fixture_level >= 5)
		fx->module.features |= ZC_FEAT_X86_586;

	if (fixture_level >= 6)
		fx->module.features |= ZC_FEAT_X86_686;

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
	cg_func_compute_cfg(&fx->func, cg_target_ops_for_module(&fx->module));
	status = cg_verify(&fx->func, cg_target_ops_for_module(&fx->module), 0, &fx->diag);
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
		"1: CALL $g+0 pcrel, {stack=16}",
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
		"1: CALL $g+0 pcrel, {stack=16}",
		"1: MOV v1.4, %eax.4",
		"1: MOV [%esp+0].4, v1.4",
		"1: MOV [%esp+4].4, $5",
		"1: CALL v0.4, {stack=16}",
		"1: MOV v2.4, %eax.4",
		"1: CALL $g+0 pcrel, {stack=0}",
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
		"1: CALL $g+0 pcrel, {stack=16}",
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
		"1: CALL $g+0 pcrel, {stack=16}",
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
		"1: CALL $ext+0 pcrel, {stack=0}",
		"1: CALL $local_one+0 pcrel, {stack=0}",
		"1: CALL $exported+0 pcrel, {stack=0}",
		"1: CALL $hidden_one+0 pcrel, {stack=0}",
		"1: RET mask=0",
		NULL
	};
	/* Position-independent code calls a symbol that may be bound elsewhere through the PLT; other code never does. */
	static const char *const call_targets_pic_expected[] = {
		"0: GOT_BASE %ebx.4",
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
	fixture_pic = 1;
	expect_function_with("call targets pic", call_targets_ir, "f", 0, 0, call_targets_pic_expected);
	fixture_pic = 0;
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
		"1: CALL $g+0 pcrel, {stack=32}",
		"1: MOV v2.4, %eax.4",
		"1: MOV v3.4, %edx.4",
		"1: MOV [%esp+0].4, v2.4",
		"1: MOV [%esp+4].4, v3.4",
		"1: CALL $g+0 pcrel, {stack=16}",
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
		"1: CALL $g+0 pcrel, {stack=64}",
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
		"1: CALL $g+0 pcrel, {stack=16}",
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
		"0: CALL $memcpy+0 pcrel, {stack=16}",
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: MOV [%esp+0].4, v1.4",
		"1: MOV [%esp+4].4, v0.4",
		"1: MOV [%esp+8].4, $40",
		"1: CALL $memcpy+0 pcrel, {stack=16}",
		"1: MOV %eax.4, v1.4",
		"1: RET_POP $4",
		NULL
	};

	expect_function_with("callee", callee_ir, "f", 0, 0, callee_expected);
	expect_function_with("caller", caller_ir, "f", 0, 0, caller_expected);
	expect_function_with("large aggregate by the library", large_aggregate_by_the_library_ir, "f", 0, 0, large_aggregate_by_the_library_expected);
}

/*
 * Checks the _Complex float result: [I386ABI] Table 2.4 returns it in edx:eax,
 * the real part in eax, with no hidden pointer and a plain ret.  A
 * _Complex double is still in memory with ret $4.
 */
static void
test_complex_float_return_isel(void)
{
	static const char *const callee_ir[] = {
		"agg A0 size 8 align 4 complex leaves 0:f32 4:f32",
		"func $f global () -> blk A0 {",
		"  slot s0 size 8 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const callee_expected[] = {
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: MOV %eax.4, [v0+0].4",
		"1: MOV %edx.4, [v0+4].4",
		"1: RET mask=3",
		NULL
	};
	static const char *const ignored_ir[] = {
		"agg A0 size 8 align 4 complex leaves 0:f32 4:f32",
		"declare func $g",
		"func $f global () -> i32 {",
		"  slot s0 size 8 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.blk $g() ret A0 [v1]",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const ignored_expected[] = {
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: CALL $g+0 pcrel, {stack=0}",
		"1: MOV [v0+0].4, %eax.4",
		"1: MOV [v0+4].4, %edx.4",
		"1: MOV %eax.4, $0",
		"1: RET mask=1",
		NULL
	};
	static const char *const used_ir[] = {
		"agg A0 size 8 align 4 complex leaves 0:f32 4:f32",
		"declare func $g",
		"func $f global () -> i32 {",
		"  slot s0 size 8 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.blk $g(i32 5) ret A0 [v1]",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const used_expected[] = {
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: MOV [%esp+0].4, $5",
		"1: CALL $g+0 pcrel, {stack=16}",
		"1: MOV [v0+0].4, %eax.4",
		"1: MOV [v0+4].4, %edx.4",
		"1: MOV v1.4, [v0+4].4",
		"1: MOV %eax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const forward_ir[] = {
		"agg A0 size 8 align 4 complex leaves 0:f32 4:f32",
		"declare func $g",
		"func $f global () -> blk A0 {",
		"  slot s0 size 8 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.blk $g() ret A0 [v1]",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const forward_expected[] = {
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: CALL $g+0 pcrel, {stack=0}",
		"1: MOV [v0+0].4, %eax.4",
		"1: MOV [v0+4].4, %edx.4",
		"1: MOV %eax.4, [v0+0].4",
		"1: MOV %edx.4, [v0+4].4",
		"1: RET mask=3",
		NULL
	};
	static const char *const double_callee_ir[] = {
		"agg A0 size 16 align 8 complex leaves 0:f64 8:f64",
		"func $f global () -> blk A0 {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const double_callee_expected[] = {
		"0: MOV v1.4, [%ebp+8].4",
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: ADD v0.4, $7",
		"1: AND v0.4, $-8",
		"1: MOV v2.4, [v0+0].4",
		"1: MOV [v1+0].4, v2.4",
		"1: MOV v2.4, [v0+4].4",
		"1: MOV [v1+4].4, v2.4",
		"1: MOV v2.4, [v0+8].4",
		"1: MOV [v1+8].4, v2.4",
		"1: MOV v2.4, [v0+12].4",
		"1: MOV [v1+12].4, v2.4",
		"1: MOV %eax.4, v1.4",
		"1: RET_POP $4",
		NULL
	};
	static const char *const double_caller_ir[] = {
		"agg A0 size 16 align 8 complex leaves 0:f64 8:f64",
		"declare func $g",
		"func $f global () -> i32 {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.blk $g() ret A0 [v1]",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const double_caller_expected[] = {
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: ADD v0.4, $7",
		"1: AND v0.4, $-8",
		"1: MOV [%esp+0].4, v0.4",
		"1: CALL $g+0 pcrel, {stack=16}",
		"1: SP_ADJUST $-4",
		"1: MOV %eax.4, $0",
		"1: RET mask=1",
		NULL
	};

	/* The same code with the x87 and without: the result is in integer registers either way. */
	expect_function_with("complex float callee", callee_ir, "f", 0, 0, callee_expected);
	expect_function_with("complex float callee soft", callee_ir, "f", 1, 0, callee_expected);
	expect_function_with("complex float result ignored", ignored_ir, "f", 0, 0, ignored_expected);
	expect_function_with("complex float result ignored soft", ignored_ir, "f", 1, 0, ignored_expected);
	expect_function_with("complex float result used", used_ir, "f", 0, 0, used_expected);
	expect_function_with("complex float passed on", forward_ir, "f", 0, 0, forward_expected);
	expect_function_with("complex float passed on soft", forward_ir, "f", 1, 0, forward_expected);

	/* A _Complex double keeps the hidden pointer and the pop. */
	expect_function_with("complex double callee", double_callee_ir, "f", 0, 0, double_callee_expected);
	expect_function_with("complex double caller", double_caller_ir, "f", 0, 0, double_caller_expected);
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
		"1: CALL $memcpy+0 pcrel, {stack=16}",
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
		"1: CALL $memset+0 pcrel, {stack=16}",
		"1: MOV [%esp+0].4, v0.4",
		"1: MOV [%esp+4].4, v2.4",
		"1: MOV [%esp+8].4, $100",
		"1: CALL $memset+0 pcrel, {stack=16}",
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
		"1: CALL $memcpy+0 pcrel, {stack=16}",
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
		"1: CALL $memset+0 pcrel, {stack=16}",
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
		"1: AND v4.4, $-4",
		"1: SUB %esp.4, v4.4",
		"1: ALLOCA_ADDR v1.4",
		"1: ADD v1.4, $15",
		"1: AND v1.4, $-16",
		"1: MOV v5.4, $40",
		"1: ADD v5.4, $15",
		"1: AND v5.4, $-4",
		"1: SUB %esp.4, v5.4",
		"1: ALLOCA_ADDR v2.4",
		"1: ADD v2.4, $15",
		"1: AND v2.4, $-16",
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
		"1: CALL $h+0 pcrel, {stack=16}",
		"1: FSTP [s6+0].8, $8",
		"1: CALL $g+0 pcrel, {stack=0}",
		"1: FPOP",
		"1: MOV v11.4, [s1+0].4",
		"1: MOV [%esp+0].4, v11.4",
		"1: MOV v12.4, [s1+4].4",
		"1: MOV [%esp+4].4, v12.4",
		"1: CALL $h+0 pcrel, {stack=16}",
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
		"1: CALL $h+0 pcrel, {stack=16}",
		"1: MOV v6.4, %eax.4",
		"1: MOV v7.4, %edx.4",
		"1: CALL $g+0 pcrel, {stack=0}",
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
		"1: CALL $__divdi3+0 pcrel, {stack=16}",
		"1: MOV v4.4, %eax.4",
		"1: MOV v5.4, %edx.4",
		"1: MOV [%esp+0].4, v4.4",
		"1: MOV [%esp+4].4, v5.4",
		"1: MOV [%esp+8].4, v2.4",
		"1: MOV [%esp+12].4, v3.4",
		"1: CALL $__muldi3+0 pcrel, {stack=16}",
		"1: MOV v6.4, %eax.4",
		"1: MOV v7.4, %edx.4",
		"1: MOV v12.4, v2.4",
		"1: MOV [%esp+0].4, v6.4",
		"1: MOV [%esp+4].4, v7.4",
		"1: MOV [%esp+8].4, v12.4",
		"1: CALL $__ashldi3+0 pcrel, {stack=16}",
		"1: MOV v8.4, %eax.4",
		"1: MOV v9.4, %edx.4",
		"1: MOV [%esp+0].4, v8.4",
		"1: MOV [%esp+4].4, v9.4",
		"1: MOV [%esp+8].4, $10",
		"1: MOV [%esp+12].4, $0",
		"1: CALL $__udivdi3+0 pcrel, {stack=16}",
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
		"1: CALL $__adddf3+0 pcrel, {stack=16}",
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
		"1: CALL $g+0 pcrel, {stack=16}",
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

/*
 * Checks the thread-local access sequences of an executable: a symbol defined in the module is local-exec (the thread pointer, which is the
 * word at %gs:0, then the symbol's constant offset from it added by an lea), and any other symbol is initial-exec (the offset read by an
 * absolute address, added to the thread pointer); the offset into the object is added with the symbol (local-exec) or after the add
 * (initial-exec).
 *
 * Values referenced: [TLS] 4.3 (IA-32 local-exec: movl %gs:0, %eax; leal x@ntpoff(%eax), %eax; initial-exec: movl x@indntpoff, %ecx;
 * movl %gs:0, %eax; addl %ecx, %eax).
 */
static void
test_tls_local_exec(void)
{
	static const char *const ir[] = {
		"object $t size 8 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: MOV v0.4, [gs:0].4",
		"1: LEA v0.4, [$t+v0+0 tls_le].4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const local_ir[] = {
		"object $t size 8 align 4 local tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		NULL
	};

	expect_function_with("local-exec", ir, "f", 0, 0, expected);

	/* A static object is as much in the module as a global one is. */
	expect_function_with("local-exec of a static object", local_ir, "f", 0, 0, expected);
}

/* Checks the initial-exec sequence: a symbol the module does not define. */
static void
test_tls_initial_exec(void)
{
	static const char *const ir[] = {
		"declare object $u tls",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $u",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: MOV v1.4, [$u+0 tls_ie].4",
		"1: MOV v0.4, [gs:0].4",
		"1: ADD v0.4, v1.4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("initial-exec", ir, "f", 0, 0, expected);
}

/* Checks the offset of a thread-local address: it goes with the symbol in local-exec and is added at the end in initial-exec, and a negative offset is added as a negative number. */
static void
test_tls_offset(void)
{
	static const char *const local_ir[] = {
		"object $t size 16 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t+8",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const local_expected[] = {
		"0: JMP b1",
		"1: MOV v0.4, [gs:0].4",
		"1: LEA v0.4, [$t+v0+8 tls_le].4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const initial_ir[] = {
		"declare object $u tls",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $u+8",
		"  v2 = globaladdr $u-4",
		"  v3 = add.i32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const initial_expected[] = {
		"0: JMP b1",
		"1: MOV v3.4, [$u+0 tls_ie].4",
		"1: MOV v0.4, [gs:0].4",
		"1: ADD v0.4, v3.4",
		"1: ADD v0.4, $8",
		"1: MOV v4.4, [$u+0 tls_ie].4",
		"1: MOV v1.4, [gs:0].4",
		"1: ADD v1.4, v4.4",
		"1: ADD v1.4, $-4",
		"1: MOV v2.4, v0.4",
		"1: ADD v2.4, v1.4",
		"1: MOV %eax.4, v2.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("local-exec with an offset", local_ir, "f", 0, 0, local_expected);
	expect_function_with("initial-exec with offsets", initial_ir, "f", 0, 0, initial_expected);
}

/* Checks a load through a thread-local address: the address is made in a register, and the load's own offset is its displacement; a load named by the symbol and an offset has the offset as its displacement too. */
static void
test_tls_folded_load(void)
{
	static const char *const local_ir[] = {
		"object $t size 16 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const local_expected[] = {
		"0: JMP b1",
		"1: MOV v0.4, [gs:0].4",
		"1: LEA v0.4, [$t+v0+0 tls_le].4",
		"1: MOV v1.4, [v0+4].4",
		"1: MOV %eax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const initial_ir[] = {
		"declare object $u tls",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $u",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const initial_expected[] = {
		"0: JMP b1",
		"1: MOV v2.4, [$u+0 tls_ie].4",
		"1: MOV v0.4, [gs:0].4",
		"1: ADD v0.4, v2.4",
		"1: MOV v1.4, [v0+4].4",
		"1: MOV %eax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const direct_ir[] = {
		"object $t size 16 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = load.i32 [$t+4] align 4",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const direct_expected[] = {
		"0: JMP b1",
		"1: MOV v1.4, [gs:0].4",
		"1: LEA v1.4, [$t+v1+0 tls_le].4",
		"1: MOV v0.4, [v1+4].4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};

	expect_function_with("local-exec load", local_ir, "f", 0, 0, local_expected);
	expect_function_with("initial-exec load", initial_ir, "f", 0, 0, initial_expected);
	expect_function_with("local-exec load named by the symbol", direct_ir, "f", 0, 0, direct_expected);
}

/*
 * Checks the general-dynamic sequence of a module that may go into a shared object: the address of the symbol's pair of words
 * in eax (an lea indexed by ebx, which the function sets up from the table), the call that finds the block, the result copied
 * out of eax, and the offset into the object added after it.  The call reads eax and destroys the caller-saved registers, and
 * a module that is not position independent has no ebx to name the pair from.
 *
 * Values referenced: [TLS] 4.1 (IA-32 general-dynamic: leal x@tlsgd(,%ebx,1), %eax; call ___tls_get_addr@PLT; the result is in eax).
 */
static void
test_tls_general_dynamic(void)
{
	static const char *const defined_ir[] = {
		"object $t size 16 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const defined_expected[] = {
		"0: GOT_BASE %ebx.4",
		"0: JMP b1",
		"1: LEA %eax.4, [$t+%ebx*1+0 tls_gd].4",
		"1: CALL [tls_get_addr].4, {stack=0}",
		"1: MOV v0.4, %eax.4",
		"1: MOV %eax.4, v0.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const offset_ir[] = {
		"declare object $u tls",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $u+8",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const offset_expected[] = {
		"0: GOT_BASE %ebx.4",
		"0: JMP b1",
		"1: LEA %eax.4, [$u+%ebx*1+0 tls_gd].4",
		"1: CALL [tls_get_addr].4, {stack=0}",
		"1: MOV v0.4, %eax.4",
		"1: ADD v0.4, $8",
		"1: MOV v1.4, [v0+4].4",
		"1: MOV %eax.4, v1.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const two_ir[] = {
		"declare object $u tls",
		"object $t size 16 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  v2 = globaladdr $u",
		"  v3 = sub.i32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const two_expected[] = {
		"0: GOT_BASE %ebx.4",
		"0: JMP b1",
		"1: LEA %eax.4, [$t+%ebx*1+0 tls_gd].4",
		"1: CALL [tls_get_addr].4, {stack=0}",
		"1: MOV v0.4, %eax.4",
		"1: LEA %eax.4, [$u+%ebx*1+0 tls_gd].4",
		"1: CALL [tls_get_addr].4, {stack=0}",
		"1: MOV v1.4, %eax.4",
		"1: MOV v2.4, v0.4",
		"1: SUB v2.4, v1.4",
		"1: MOV %eax.4, v2.4",
		"1: RET mask=1",
		NULL
	};
	struct cg_operand target;
	struct cg_inst call;
	struct cg_operand_info info;

	fixture_pic = 1;
	fixture_shared = 1;
	expect_function_with("general-dynamic of a defined symbol", defined_ir, "f", 0, 0, defined_expected);
	expect_function_with("general-dynamic with an offset and a load", offset_ir, "f", 0, 0, offset_expected);
	expect_function_with("general-dynamic of two symbols", two_ir, "f", 0, 0, two_expected);
	fixture_shared = 0;
	fixture_pic = 0;

	/* The call that finds a block reads eax and destroys the registers any call destroys; a call of a symbol does not read eax. */
	target = cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 0, 4);
	target.u.mem.ref = CG_REF_TLS_GD;
	memset(&call, 0, sizeof(call));
	call.opcode = I386_CALL;
	call.operand_count = 2;
	call.op[0] = target;
	call.op[1] = cg_opd_imm(0, 4);
	i386_operand_info(&call, &info);
	CHECK(info.is_call);
	CHECK_U64(info.implicit_uses != NULL ? info.implicit_uses[0] : CG_REG_NONE, I386_EAX);
	CHECK_U64(info.implicit_uses != NULL ? info.implicit_uses[1] : 0, CG_REG_NONE);
	CHECK_U64(info.clobbers[0], I386_EAX);
	call.op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
	i386_operand_info(&call, &info);
	CHECK(info.implicit_uses == NULL);
}

/*
 * Checks regparm: what arrives in eax, edx and ecx is moved out first, before a load from the stack; a call moves its register arguments in just before the call, which names how many registers carry them; a result in memory has its address in eax and is returned with a plain ret; an aggregate in a register is refused.
 */
static void
test_lower_regparm(void)
{
	static const char *const entry_ir[] = {
		"func $f global regparm2 (i32 v1, i32 v2, i32 v3) -> i32 {",
		"b0:",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const entry_expected[] = {
		"0: MOV v0.4, %eax.4",
		"0: MOV v1.4, %edx.4",
		"0: MOV v2.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV %eax.4, v2.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const entry_pair_ir[] = {
		"func $f global regparm3 (i8 v1, i64 v2) -> i32 {",
		"b0:",
		"  ret 0",
		"}",
		NULL
	};
	/* The halves of the long long are v0 and v1, numbered before the char: the char is in eax, the long long in edx:ecx. */
	static const char *const entry_pair_expected[] = {
		"0: MOV v2.4, %eax.4",
		"0: MOV v0.4, %edx.4",
		"0: MOV v1.4, %ecx.4",
		"0: JMP b1",
		"1: MOV %eax.4, $0",
		"1: RET mask=1",
		NULL
	};
	static const char *const entry_result_ir[] = {
		"agg A0 size 12 align 4",
		"func $f global regparm2 (i32 v1, i32 v2) -> blk A0 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  ret v3",
		"}",
		NULL
	};
	/* The address of the result is in eax and the first int in edx; the second int is the first word on the stack; the return is a plain ret. */
	static const char *const entry_result_expected[] = {
		"0: MOV v3.4, %eax.4",
		"0: MOV v0.4, %edx.4",
		"0: MOV v1.4, [%ebp+8].4",
		"0: JMP b1",
		"1: LEA v2.4, [s0+0].4",
		"1: MOV v4.4, [v2+0].4",
		"1: MOV [v3+0].4, v4.4",
		"1: MOV v4.4, [v2+4].4",
		"1: MOV [v3+4].4, v4.4",
		"1: MOV v4.4, [v2+8].4",
		"1: MOV [v3+8].4, v4.4",
		"1: MOV %eax.4, v3.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const call_ir[] = {
		"declare func $g",
		"func $f global (i32 v1, i32 v2, i32 v3) -> i32 {",
		"b0:",
		"  v4 = call.i32 $g(i32 v1, i32 v2, i32 v3) regparm2",
		"  ret v4",
		"}",
		NULL
	};
	/* The third int is stored first; the two registers are loaded together before the call, which names 2 registers. */
	static const char *const call_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: JMP b1",
		"1: MOV [%esp+0].4, v2.4",
		"1: MOV %eax.4, v0.4",
		"1: MOV %edx.4, v1.4",
		"1: CALL $g+0 pcrel, {stack=16}, {stack=2}",
		"1: MOV v3.4, %eax.4",
		"1: MOV %eax.4, v3.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const call_result_ir[] = {
		"agg A0 size 12 align 4",
		"declare func $g",
		"func $f global () -> i32 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.blk $g(i32 7) regparm2 ret A0 [v1]",
		"  ret 0",
		"}",
		NULL
	};
	/* The address of the result is in eax, the 7 in edx, nothing is on the stack and nothing is popped after the call. */
	static const char *const call_result_expected[] = {
		"0: JMP b1",
		"1: LEA v0.4, [s0+0].4",
		"1: MOV %eax.4, v0.4",
		"1: MOV %edx.4, $7",
		"1: CALL $g+0 pcrel, {stack=0}, {stack=2}",
		"1: MOV %eax.4, $0",
		"1: RET mask=1",
		NULL
	};
	static const char *const call_pair_ir[] = {
		"declare func $g",
		"func $f global (i64 v1, i8 v2) -> i64 {",
		"b0:",
		"  v3 = call.i64 $g(i64 v1, i8 v2) regparm3",
		"  ret v3",
		"}",
		NULL
	};
	/* The long long is in eax:edx and the char in ecx, all three registers. */
	static const char *const call_pair_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOVZX v4.4, [%ebp+16].1",
		"0: JMP b1",
		"1: MOV %eax.4, v0.4",
		"1: MOV %edx.4, v1.4",
		"1: MOV %ecx.4, v4.4",
		"1: CALL $g+0 pcrel, {stack=0}, {stack=3}",
		"1: MOV v2.4, %eax.4",
		"1: MOV v3.4, %edx.4",
		"1: MOV %eax.4, v2.4",
		"1: MOV %edx.4, v3.4",
		"1: RET mask=3",
		NULL
	};
	static const char *const call_aggregate_ir[] = {
		"agg A0 size 4 align 4",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1) regparm1",
		"  ret",
		"}",
		NULL
	};
	static const char *const entry_aggregate_ir[] = {
		"agg A0 size 4 align 4",
		"func $f global regparm1 (blk A0 s0) -> void {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	struct cg_inst call;
	struct cg_operand_info info;

	expect_function_with("regparm entry", entry_ir, "f", 0, 0, entry_expected);
	expect_function_with("regparm entry with a long long", entry_pair_ir, "f", 0, 0, entry_pair_expected);
	expect_function_with("regparm entry with a result in memory", entry_result_ir, "f", 0, 0, entry_result_expected);
	expect_function_with("regparm call", call_ir, "f", 0, 0, call_expected);
	expect_function_with("regparm call with a result in memory", call_result_ir, "f", 0, 0, call_result_expected);
	expect_function_with("regparm call with a long long and a char", call_pair_ir, "f", 0, 0, call_pair_expected);

	/* An aggregate that would go in a register is refused, the call naming its place and the entry the function. */
	expect_refusal("aggregate argument", call_aggregate_ir, "f", 0, "an aggregate argument of a function with the regparm attribute is not supported");
	expect_refusal("aggregate parameter", entry_aggregate_ir, "f", 0, "f: an aggregate parameter of a function with the regparm attribute is not supported");

	/* The call reads the registers that carry arguments: none when it names none, the first one, two or three otherwise. */
	memset(&call, 0, sizeof(call));
	call.opcode = I386_CALL;
	call.operand_count = 3;
	call.op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
	call.op[1] = cg_opd_imm(0, 4);
	call.op[2] = cg_opd_imm(1, 4);
	i386_operand_info(&call, &info);
	CHECK(info.is_call);
	CHECK(info.implicit_uses != NULL);
	CHECK_U64(info.implicit_uses[0], I386_EAX);
	CHECK_U64(info.implicit_uses[1], CG_REG_NONE);
	call.op[2] = cg_opd_imm(2, 4);
	i386_operand_info(&call, &info);
	CHECK_U64(info.implicit_uses[0], I386_EAX);
	CHECK_U64(info.implicit_uses[1], I386_EDX);
	CHECK_U64(info.implicit_uses[2], CG_REG_NONE);
	call.op[2] = cg_opd_imm(3, 4);
	i386_operand_info(&call, &info);
	CHECK_U64(info.implicit_uses[0], I386_EAX);
	CHECK_U64(info.implicit_uses[1], I386_EDX);
	CHECK_U64(info.implicit_uses[2], I386_ECX);
	CHECK_U64(info.implicit_uses[3], CG_REG_NONE);
	call.operand_count = 2;
	i386_operand_info(&call, &info);
	CHECK(info.implicit_uses == NULL);
}

/* Checks lower refusals: what this selection does not do is reported, naming the function and the operation, and lowering fails. */
static void
test_lower_refusals(void)
{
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

	/* A thread-local object of a module that may be shared is reached by the general-dynamic sequence, which names its pair of words from ebx, so the module must be position independent. */
	fixture_shared = 1;
	expect_refusal("thread-local", thread_ir, "f", 0, "general-dynamic thread-local");
	expect_refusal("thread-local address in a register", thread_vreg_ir, "f", 0, "general-dynamic thread-local");
	fixture_shared = 0;

	/* A rotation stays two shifts on this target, so the operation has no form. */
	expect_refusal("rotation", rotate_ir, "f", 0, "i386 has no lowering for the operation rotl");

	/* va_start in a function that does not take "..." is a mistake of the caller. */
	expect_refusal("va_start", start_ir, "f", 0, "not variadic");

	/* A thread-local object of a module that may be shared is not refused in position-independent code: the general-dynamic sequence is made. */
	fixture_shared = 1;
	fixture_parse(&fx, thread_ir, 0);
	fixture_shared = 0;
	if (fx.parsed) {
		fx.module.pic = 1;
		fx.ir = fixture_function(&fx, "f");
		cg_func_init(&fx.func, &fx.arena, "f");
		status = i386_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, 0);
		fx.lowered = 1;
		CHECK_U64(fx.diag.error_count, 0);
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
	{ I386_UD2, 0, 0, 0, 0, 0, 0, 0, 0 },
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
	seen[I386_ATOMIC8]++;
	seen[I386_ASM]++;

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

	/* A byte in a register of an atomic operation is dl, since only eax, ecx, edx and ebx have a byte form: the exchanged byte of an exchange and of an exchange-and-add is the first operand. */
	inst = make_register_inst(I386_XCHG);
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 1);
	inst.op[1] = cg_opd_mem(CG_VREG_BASE + 1, CG_REG_NONE, 1, 0, 1);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.fixed[0], I386_EDX);
	inst.opcode = I386_LOCK_XADD;
	ask_operand_info(&inst, &info);
	CHECK_U64(info.fixed[0], I386_EDX);

	/* The same registers of 4 bytes are free. */
	inst.op[0] = cg_opd_reg(CG_VREG_BASE, 4);
	inst.op[1] = cg_opd_mem(CG_VREG_BASE + 1, CG_REG_NONE, 1, 0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.fixed[0], CG_REG_NONE);
	inst.opcode = I386_XCHG;
	ask_operand_info(&inst, &info);
	CHECK_U64(info.fixed[0], CG_REG_NONE);

	/* The compare-and-exchange compares eax and takes the new byte in dl. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = I386_LOCK_CMPXCHG;
	inst.operand_count = 3;
	inst.op[0] = cg_opd_reg(I386_EAX, 1);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE, 1);
	inst.op[2] = cg_opd_mem(CG_VREG_BASE + 1, CG_REG_NONE, 1, 0, 1);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.fixed[0], I386_EAX);
	CHECK_U64(info.fixed[1], I386_EDX);
	inst.op[0] = cg_opd_reg(I386_EAX, 4);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE, 4);
	inst.op[2] = cg_opd_mem(CG_VREG_BASE + 1, CG_REG_NONE, 1, 0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.fixed[0], I386_EAX);
	CHECK_U64(info.fixed[1], CG_REG_NONE);

	/* The locked arithmetic takes a byte in dl, and takes a 4-byte register or an immediate anywhere. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = I386_LOCK_ARITH;
	inst.operand_count = 3;
	inst.op[0] = cg_opd_mem(CG_VREG_BASE + 1, CG_REG_NONE, 1, 0, 1);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE, 1);
	inst.op[2] = cg_opd_imm(I386_AND, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.fixed[1], I386_EDX);
	inst.op[1] = cg_opd_reg(CG_VREG_BASE, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.fixed[1], CG_REG_NONE);
	inst.op[1] = cg_opd_imm(6, 1);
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

	/* The expansion of an 8-byte atomic access names no register but destroys eax, ecx, edx, ebx and esi. */
	inst = make_register_inst(I386_ATOMIC8);
	inst.operand_count = 4;
	inst.op[0] = cg_opd_imm(3, 4);
	inst.op[1] = cg_opd_slot(0, 0, 4);
	inst.op[2] = cg_opd_slot(1, 0, 4);
	inst.op[3] = cg_opd_slot(2, 0, 4);
	ask_operand_info(&inst, &info);
	CHECK_U64(info.flags[0], 0);
	CHECK_U64(info.flags[1], 0);
	CHECK_U64(info.flags[2], 0);
	CHECK_U64(info.flags[3], 0);
	CHECK_U64(info.is_terminator, 0);
	CHECK_U64(info.is_call, 0);
	CHECK_U64(list_length(info.implicit_uses), 0);
	CHECK_U64(list_length(info.implicit_defs), 0);
	CHECK_U64(list_length(info.clobbers), 5);
	CHECK(list_has(info.clobbers, I386_EAX));
	CHECK(list_has(info.clobbers, I386_ECX));
	CHECK(list_has(info.clobbers, I386_EDX));
	CHECK(list_has(info.clobbers, I386_EBX));
	CHECK(list_has(info.clobbers, I386_ESI));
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

/*
 * The tests of the atomic operations of a 486 and later and of the fence.
 *
 * The expected machine code is written from the rules of the selection: a load is a plain load (a byte or a half zero-extended); a store
 * is a plain store, and a sequentially consistent one an exchange; an exchange, an add and a subtract are one locked instruction on a
 * register that holds the operand and takes the old value, the subtract with the operand negated first; an and, an or and a xor are
 * one locked instruction on memory when the result is not used, and otherwise a loop of compare-and-exchange; a compare-and-exchange
 * sets one of two constants in two blocks; a sequentially consistent fence is a locked OR of zero into the top of the stack, and the
 * weaker ones are nothing.  A byte that goes through an exchange, an add or a compare-and-exchange is in dl.
 */

/* Lowers a function whose text is a signature, one instruction and the line that returns, and compares it with the expected machine code. */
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

/* Checks atomic load store 486: every order of a load is a plain load, and a store is plain unless it is sequentially consistent, which exchanges. */
static void
test_atomic_load_store_486(void)
{
	static const char *const memory_ir[] = {
		"func $f global (i32 v1, i8 v2, i16 v3, i32 v4) -> i32 {",
		"b0:",
		"  v5 = atomic.load.i8 [v1] relaxed",
		"  v6 = atomic.load.i16 [v1] acquire",
		"  v7 = atomic.load.i32 [v1] seq_cst",
		"  atomic.store.i8 [v1], v2 relaxed",
		"  atomic.store.i16 [v1], v3 release",
		"  atomic.store.i32 [v1], v4 relaxed",
		"  atomic.store.i8 [v1], v2 seq_cst",
		"  atomic.store.i16 [v1], v3 seq_cst",
		"  atomic.store.i32 [v1], v4 seq_cst",
		"  atomic.store.i32 [v1], 5 seq_cst",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const memory_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOVZX v1.4, [%ebp+12].1",
		"0: MOVZX v2.4, [%ebp+16].2",
		"0: MOV v3.4, [%ebp+20].4",
		"0: JMP b1",
		"1: MOVZX v4.4, [v0+0].1",
		"1: MOVZX v5.4, [v0+0].2",
		"1: MOV v6.4, [v0+0].4",
		"1: MOV %edx.4, v1.4",
		"1: MOV [v0+0].1, %edx.1",
		"1: MOV [v0+0].2, v2.2",
		"1: MOV [v0+0].4, v3.4",
		"1: MOV %edx.4, v1.4",
		"1: XCHG %edx.1, [v0+0].1",
		"1: MOV v7.4, v2.4",
		"1: XCHG v7.2, [v0+0].2",
		"1: MOV v8.4, v3.4",
		"1: XCHG v8.4, [v0+0].4",
		"1: MOV v9.4, $5",
		"1: XCHG v9.4, [v0+0].4",
		"1: MOV %eax.4, v6.4",
		"1: RET mask=1",
		NULL
	};

	/* The 486 and the later CPUs select the same code for these sizes. */
	fixture_level = 4;
	expect_function_with("atomic loads and stores, 486", memory_ir, "f", 0, 0, memory_expected);
	fixture_level = 5;
	expect_function_with("atomic loads and stores, 586", memory_ir, "f", 0, 0, memory_expected);
	fixture_level = 6;
	expect_function_with("atomic loads and stores, 686", memory_ir, "f", 0, 0, memory_expected);
	fixture_level = 0;
}

/* Checks atomic rmw 486: exchange, add and subtract, and the bit operations with the result used and not used, for every width. */
static void
test_atomic_rmw_486(void)
{
	static const char *const word_signature = "func $f global (i32 v1, i32 v2) -> i32 {";
	static const char *const word_return = "  ret v3";
	static const char *const xchg32[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOV v1.4, [%ebp+12].4", "0: JMP b1",
		"1: MOV v2.4, v1.4", "1: XCHG v2.4, [v0+0].4", "1: MOV %eax.4, v2.4", "1: RET mask=1", NULL
	};
	static const char *const add32[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOV v1.4, [%ebp+12].4", "0: JMP b1",
		"1: MOV v2.4, v1.4", "1: LOCK_XADD v2.4, [v0+0].4", "1: MOV %eax.4, v2.4", "1: RET mask=1", NULL
	};
	static const char *const sub32[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOV v1.4, [%ebp+12].4", "0: JMP b1",
		"1: MOV v2.4, v1.4", "1: NEG v2.4", "1: LOCK_XADD v2.4, [v0+0].4", "1: MOV %eax.4, v2.4", "1: RET mask=1", NULL
	};
	static const char *const add_constant[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: JMP b1",
		"1: MOV v1.4, $3", "1: LOCK_XADD v1.4, [v0+0].4", "1: MOV %eax.4, v1.4", "1: RET mask=1", NULL
	};
	static const char *const and_unused[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOV v1.4, [%ebp+12].4", "0: JMP b1",
		"1: LOCK_ARITH [v0+0].4, v1.4, AND", "1: MOV %eax.4, v1.4", "1: RET mask=1", NULL
	};
	static const char *const or_unused_constant[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: JMP b1",
		"1: LOCK_ARITH [v0+0].4, $255, OR", "1: MOV %eax.4, v0.4", "1: RET mask=1", NULL
	};
	static const char *const and_loop[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOV v1.4, [%ebp+12].4", "0: JMP b1",
		"1: MOV %eax.4, [v0+0].4", "1: JMP b2",
		"2: MOV v3.4, %eax.4", "2: AND v3.4, v1.4", "2: LOCK_CMPXCHG %eax.4, v3.4, [v0+0].4", "2: JCC NE, b2", "2: JMP b3",
		"3: MOV v2.4, %eax.4", "3: MOV %eax.4, v2.4", "3: RET mask=1", NULL
	};
	static const char *const xor_loop_constant[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: JMP b1",
		"1: MOV %eax.4, [v0+0].4", "1: JMP b2",
		"2: MOV v2.4, %eax.4", "2: XOR v2.4, $1", "2: LOCK_CMPXCHG %eax.4, v2.4, [v0+0].4", "2: JCC NE, b2", "2: JMP b3",
		"3: MOV v1.4, %eax.4", "3: MOV %eax.4, v1.4", "3: RET mask=1", NULL
	};
	static const char *const add_byte[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOVZX v1.4, [%ebp+12].1", "0: JMP b1",
		"1: MOV %edx.4, v1.4", "1: LOCK_XADD %edx.1, [v0+0].1", "1: MOV v2.4, %edx.4", "1: MOV %eax.4, v2.4", "1: RET mask=1", NULL
	};
	static const char *const sub_byte[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOVZX v1.4, [%ebp+12].1", "0: JMP b1",
		"1: MOV %edx.4, v1.4", "1: NEG %edx.4", "1: LOCK_XADD %edx.1, [v0+0].1", "1: MOV v2.4, %edx.4", "1: MOV %eax.4, v2.4", "1: RET mask=1", NULL
	};
	static const char *const xchg_byte[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOVZX v1.4, [%ebp+12].1", "0: JMP b1",
		"1: MOV %edx.4, v1.4", "1: XCHG %edx.1, [v0+0].1", "1: MOV v2.4, %edx.4", "1: MOV %eax.4, v2.4", "1: RET mask=1", NULL
	};
	static const char *const and_byte_loop[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOVZX v1.4, [%ebp+12].1", "0: JMP b1",
		"1: MOVZX %eax.4, [v0+0].1", "1: JMP b2",
		"2: MOV %edx.4, %eax.4", "2: AND %edx.4, v1.4", "2: LOCK_CMPXCHG %eax.1, %edx.1, [v0+0].1", "2: JCC NE, b2", "2: JMP b3",
		"3: MOV v2.4, %eax.4", "3: MOV %eax.4, v2.4", "3: RET mask=1", NULL
	};
	static const char *const or_byte_unused[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOVZX v1.4, [%ebp+12].1", "0: JMP b1",
		"1: MOV %edx.4, v1.4", "1: LOCK_ARITH [v0+0].1, %edx.1, OR", "1: MOV %eax.4, v0.4", "1: RET mask=1", NULL
	};
	static const char *const xor_byte_constant[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: JMP b1",
		"1: LOCK_ARITH [v0+0].1, $-56, XOR", "1: MOV %eax.4, v0.4", "1: RET mask=1", NULL
	};
	static const char *const and_half_unused[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOVZX v1.4, [%ebp+12].2", "0: JMP b1",
		"1: LOCK_ARITH [v0+0].2, v1.2, AND", "1: MOV %eax.4, v0.4", "1: RET mask=1", NULL
	};
	static const char *const add_half[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOVZX v1.4, [%ebp+12].2", "0: JMP b1",
		"1: MOV v2.4, v1.4", "1: LOCK_XADD v2.2, [v0+0].2", "1: MOV %eax.4, v2.4", "1: RET mask=1", NULL
	};
	static const char *const or_half_loop[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOVZX v1.4, [%ebp+12].2", "0: JMP b1",
		"1: MOVZX %eax.4, [v0+0].2", "1: JMP b2",
		"2: MOV v3.4, %eax.4", "2: OR v3.4, v1.4", "2: LOCK_CMPXCHG %eax.2, v3.2, [v0+0].2", "2: JCC NE, b2", "2: JMP b3",
		"3: MOV v2.4, %eax.4", "3: MOV %eax.4, v2.4", "3: RET mask=1", NULL
	};
	static const char *const xchg_half_constant[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: JMP b1",
		"1: MOV v1.4, $9", "1: XCHG v1.2, [v0+0].2", "1: MOV %eax.4, v1.4", "1: RET mask=1", NULL
	};

	/* The word operations. */
	fixture_level = 4;
	expect_atomic_function("rmw xchg word", word_signature, "  v3 = atomic.rmw.xchg.i32 [v1], v2 seq_cst", word_return, xchg32);
	expect_atomic_function("rmw add word", word_signature, "  v3 = atomic.rmw.add.i32 [v1], v2 seq_cst", word_return, add32);
	expect_atomic_function("rmw sub word", word_signature, "  v3 = atomic.rmw.sub.i32 [v1], v2 acq_rel", word_return, sub32);
	expect_atomic_function("rmw add constant", "func $f global (i32 v1) -> i32 {", "  v2 = atomic.rmw.add.i32 [v1], 3 relaxed", "  ret v2", add_constant);
	expect_atomic_function("rmw and word, result unused", word_signature, "  v3 = atomic.rmw.and.i32 [v1], v2 seq_cst", "  ret v2", and_unused);
	expect_atomic_function("rmw or constant, result unused", "func $f global (i32 v1) -> i32 {", "  v2 = atomic.rmw.or.i32 [v1], 255 seq_cst", "  ret v1", or_unused_constant);
	expect_atomic_function("rmw and word, result used", word_signature, "  v3 = atomic.rmw.and.i32 [v1], v2 seq_cst", word_return, and_loop);
	expect_atomic_function("rmw xor constant, result used", "func $f global (i32 v1) -> i32 {", "  v2 = atomic.rmw.xor.i32 [v1], 1 seq_cst", "  ret v2", xor_loop_constant);

	/* The byte operations: the byte is in dl, and a loop's arithmetic is a word wide. */
	expect_atomic_function("rmw add byte", "func $f global (i32 v1, i8 v2) -> i8 {", "  v3 = atomic.rmw.add.i8 [v1], v2 seq_cst", word_return, add_byte);
	expect_atomic_function("rmw sub byte", "func $f global (i32 v1, i8 v2) -> i8 {", "  v3 = atomic.rmw.sub.i8 [v1], v2 seq_cst", word_return, sub_byte);
	expect_atomic_function("rmw xchg byte", "func $f global (i32 v1, i8 v2) -> i8 {", "  v3 = atomic.rmw.xchg.i8 [v1], v2 seq_cst", word_return, xchg_byte);
	expect_atomic_function("rmw and byte, result used", "func $f global (i32 v1, i8 v2) -> i8 {", "  v3 = atomic.rmw.and.i8 [v1], v2 seq_cst", word_return, and_byte_loop);
	expect_atomic_function("rmw or byte, result unused", "func $f global (i32 v1, i8 v2) -> i32 {", "  v3 = atomic.rmw.or.i8 [v1], v2 seq_cst", "  ret v1", or_byte_unused);
	expect_atomic_function("rmw xor byte constant", "func $f global (i32 v1) -> i32 {", "  v2 = atomic.rmw.xor.i8 [v1], 200 relaxed", "  ret v1", xor_byte_constant);

	/* The half operations use the 16-bit registers, which all exist. */
	expect_atomic_function("rmw and half, result unused", "func $f global (i32 v1, i16 v2) -> i32 {", "  v3 = atomic.rmw.and.i16 [v1], v2 seq_cst", "  ret v1", and_half_unused);
	expect_atomic_function("rmw add half", "func $f global (i32 v1, i16 v2) -> i16 {", "  v3 = atomic.rmw.add.i16 [v1], v2 seq_cst", word_return, add_half);
	expect_atomic_function("rmw or half, result used", "func $f global (i32 v1, i16 v2) -> i16 {", "  v3 = atomic.rmw.or.i16 [v1], v2 seq_cst", word_return, or_half_loop);
	expect_atomic_function("rmw xchg half constant", "func $f global (i32 v1) -> i16 {", "  v2 = atomic.rmw.xchg.i16 [v1], 9 seq_cst", "  ret v2", xchg_half_constant);
	fixture_level = 0;
}

/* Checks cmpxchg 486: the expected value is loaded into eax, the locked instruction compares, and the two blocks set the result and write the value found back. */
static void
test_cmpxchg_486(void)
{
	static const char *const word_signature = "func $f global (i32 v1, i32 v2, i32 v3) -> i32 {";
	static const char *const word_expected[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOV v1.4, [%ebp+12].4", "0: MOV v2.4, [%ebp+16].4", "0: JMP b1",
		"1: MOV %eax.4, [v1+0].4", "1: LOCK_CMPXCHG %eax.4, v2.4, [v0+0].4", "1: JCC E, b3", "1: JMP b2",
		"2: MOV [v1+0].4, %eax.4", "2: MOV v3.4, $0", "2: JMP b4",
		"3: MOV v3.4, $1", "3: JMP b4",
		"4: MOV %eax.4, v3.4", "4: RET mask=1", NULL
	};
	static const char *const constant_expected[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOV v1.4, [%ebp+12].4", "0: JMP b1",
		"1: MOV v3.4, $9", "1: MOV %eax.4, [v1+0].4", "1: LOCK_CMPXCHG %eax.4, v3.4, [v0+0].4", "1: JCC E, b3", "1: JMP b2",
		"2: MOV [v1+0].4, %eax.4", "2: MOV v2.4, $0", "2: JMP b4",
		"3: MOV v2.4, $1", "3: JMP b4",
		"4: MOV %eax.4, v2.4", "4: RET mask=1", NULL
	};
	static const char *const byte_expected[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOV v1.4, [%ebp+12].4", "0: MOVZX v2.4, [%ebp+16].1", "0: JMP b1",
		"1: MOVZX %eax.4, [v1+0].1", "1: MOV %edx.4, v2.4", "1: LOCK_CMPXCHG %eax.1, %edx.1, [v0+0].1", "1: JCC E, b3", "1: JMP b2",
		"2: MOV [v1+0].1, %eax.1", "2: MOV v3.4, $0", "2: JMP b4",
		"3: MOV v3.4, $1", "3: JMP b4",
		"4: MOV %eax.4, v3.4", "4: RET mask=1", NULL
	};
	static const char *const half_expected[] = {
		"0: MOV v0.4, [%ebp+8].4", "0: MOV v1.4, [%ebp+12].4", "0: MOVZX v2.4, [%ebp+16].2", "0: JMP b1",
		"1: MOVZX %eax.4, [v1+0].2", "1: LOCK_CMPXCHG %eax.2, v2.2, [v0+0].2", "1: JCC E, b3", "1: JMP b2",
		"2: MOV [v1+0].2, %eax.2", "2: MOV v3.4, $0", "2: JMP b4",
		"3: MOV v3.4, $1", "3: JMP b4",
		"4: MOV %eax.4, v3.4", "4: RET mask=1", NULL
	};

	/* A word, a word given as a constant, a byte and a half. */
	fixture_level = 4;
	expect_atomic_function("cmpxchg word", word_signature, "  v4 = cmpxchg.i32 [v1], [v2], v3 seq_cst seq_cst", "  ret v4", word_expected);
	expect_atomic_function("cmpxchg word constant", "func $f global (i32 v1, i32 v2) -> i32 {", "  v3 = cmpxchg.i32 [v1], [v2], 9 acq_rel acquire", "  ret v3", constant_expected);
	expect_atomic_function("cmpxchg byte", "func $f global (i32 v1, i32 v2, i8 v3) -> i32 {", "  v4 = cmpxchg.i8 [v1], [v2], v3 seq_cst seq_cst", "  ret v4", byte_expected);
	expect_atomic_function("cmpxchg half", "func $f global (i32 v1, i32 v2, i16 v3) -> i32 {", "  v4 = cmpxchg.i16 [v1], [v2], v3 seq_cst relaxed", "  ret v4", half_expected);
	fixture_level = 0;
}

/* Checks the lowering of inline assembly: the registers of the operands, the order of the moves around esi, and the refusals. */
static void
test_lower_asm(void)
{
	static const char *const xchg_ir[] = {
		"func $f global (i32 v1) -> void {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  asm \"xchgl %0, %1\" (out r.i32 [v2], in m.void [v1], in 0.i32 1) memory !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const xchg_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: LEA v1.4, [s0+0].4",
		"1: MOV %ecx.4, v0.4",
		"1: MOV %eax.4, $1",
		"1: ASM",
		"1: MOV v2.4, %eax.4",
		"1: MOV [v1+0].4, v2.4",
		"1: RET mask=0",
		NULL
	};
	static const char *const string_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: MOV v1.4, [%ebp+12].4",
		"0: MOV v2.4, [%ebp+16].4",
		"0: JMP b1",
		"1: LEA v3.4, [s0+0].4",
		"1: LEA v4.4, [s1+0].4",
		"1: LEA v5.4, [s2+0].4",
		"1: MOV %edi.4, v0.4",
		"1: MOV %ecx.4, v2.4",
		"1: MOV %esi.4, v1.4",
		"1: ASM",
		"1: MOV v6.4, %esi.4",
		"1: MOV v7.4, %edi.4",
		"1: MOV v8.4, %ecx.4",
		"1: MOV [v3+0].4, v7.4",
		"1: MOV [v4+0].4, v6.4",
		"1: MOV [v5+0].4, v8.4",
		"1: RET mask=0",
		NULL
	};
	static const char *const string_ir[] = {
		"func $g global (i32 v1, i32 v2, i32 v3) -> void {",
		"  slot s0 size 4 align 4 taken",
		"  slot s1 size 4 align 4 taken",
		"  slot s2 size 4 align 4 taken",
		"b0:",
		"  v4 = slotaddr s0",
		"  v5 = slotaddr s1",
		"  v6 = slotaddr s2",
		"  asm \"rep movsl\" (out D.i32 [v4], out S.i32 [v5], out c.i32 [v6], in 0.i32 v1, in 1.i32 v2, in 2.i32 v3) memory !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const wide_ir[] = {
		"func $h global () -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  asm \"rdtsc\" (out r.i64 [v1]) !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const byte_ir[] = {
		"func $k global (i8 v1) -> void {",
		"b0:",
		"  asm \"incb %0\" (in S.i8 v1) !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const ebx_ir[] = {
		"func $c global () -> void {",
		"b0:",
		"  asm \"cpuid\" () clobber(\"ebx\") !volatile",
		"  ret",
		"}",
		NULL
	};

	expect_function_with("asm exchange", xchg_ir, "f", 0, 0, xchg_expected);
	expect_function_with("asm string move", string_ir, "g", 0, 0, string_expected);
	expect_refusal("asm 8-byte register operand", wide_ir, "h", 0, "more than a register of i386 holds");
	expect_refusal("asm byte in esi", byte_ir, "k", 0, "has no byte form");
	fixture_pic = 1;
	expect_refusal("asm ebx in position-independent code", ebx_ir, "c", 0, "uses ebx");
	fixture_pic = 0;
}

/* Checks fence all levels: only a sequentially consistent thread fence is an instruction, a locked or of zero into the top of the stack, on every CPU including the 386. */
static void
test_fence_all_levels(void)
{
	static const char *const fences_ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  fence relaxed",
		"  fence consume",
		"  fence acquire",
		"  fence release",
		"  fence acq_rel",
		"  fence.signal seq_cst",
		"  fence.signal acquire",
		"  ret",
		"}",
		NULL
	};
	static const char *const sequential_ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  fence seq_cst",
		"  fence acquire",
		"  fence seq_cst",
		"  ret",
		"}",
		NULL
	};
	static const char *const fences_expected[] = {
		"0: JMP b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const sequential_expected[] = {
		"0: JMP b1",
		"1: LOCK_ARITH [%esp+0].4, $0, OR",
		"1: LOCK_ARITH [%esp+0].4, $0, OR",
		"1: RET mask=0",
		NULL
	};
	unsigned levels[4];
	unsigned number;

	/* No order but the strongest, and no signal fence, is an instruction, on every CPU the 386 included. */
	levels[0] = 0;
	levels[1] = 4;
	levels[2] = 5;
	levels[3] = 6;
	for (number = 0;
	     number < 4;
	     number++) {
		fixture_level = levels[number];
		expect_function_with("weak and signal fences", fences_ir, "f", 0, 0, fences_expected);
		expect_function_with("sequentially consistent fences", sequential_ir, "f", 0, 0, sequential_expected);
	}

	fixture_level = 0;
}

/* Tells whether lowering an atomic operation of a module of a level of the instruction set aborts: 1 or 0. */
static int
atomic_lowering_aborts(
	const char *const *ir_lines,
	unsigned level)
{
	struct fixture fx;
	int wait_status;
	pid_t child;
	pid_t waited;

	/* Flushes the output so that the child does not repeat it. */
	fflush(stdout);
	child = fork();
	if (child == 0) {
		/* The child lowers the function with its error output thrown away, and ends normally if nothing aborts. */
		check_child_no_core();
		(void)freopen("/dev/null", "w", stderr);
		fixture_level = level;
		fixture_parse(&fx, ir_lines, 0);
		fx.ir = fixture_function(&fx, "f");
		cg_func_init(&fx.func, &fx.arena, "f");
		(void)i386_lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		_exit(0);
	}

	/* Waits for the child and looks at how it ended. */
	waited = waitpid(child, &wait_status, 0);
	CHECK(waited == child);
	if (WIFSIGNALED(wait_status) && WTERMSIG(wait_status) == SIGABRT)
		return 1;

	/* It ended in some other way. */
	return 0;
}

/* Checks atomic 386 not selected: an atomic operation wider than the CPU's own instructions reach is a call by the time of the selection, so one that arrives is a broken invariant. */
static void
test_atomic_386_not_selected(void)
{
	static const char *const word_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = atomic.load.i32 [v1] seq_cst",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const byte_ir[] = {
		"func $f global (i32 v1, i8 v2) -> i32 {",
		"b0:",
		"  v3 = atomic.rmw.add.i8 [v1], v2 seq_cst",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const wide_ir[] = {
		"func $f global (i32 v1) -> i64 {",
		"b0:",
		"  v2 = atomic.load.i64 [v1] seq_cst",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const compare_ir[] = {
		"func $f global (i32 v1, i32 v2, i32 v3) -> i32 {",
		"b0:",
		"  v4 = cmpxchg.i32 [v1], [v2], v3 seq_cst seq_cst",
		"  ret v4",
		"}",
		NULL
	};

	/* A 386 has none of the instructions: every size is a call before the selection. */
	CHECK_I64(atomic_lowering_aborts(word_ir, 0), 1);
	CHECK_I64(atomic_lowering_aborts(byte_ir, 0), 1);
	CHECK_I64(atomic_lowering_aborts(compare_ir, 0), 1);

	/* A 486 has no 8-byte instruction either. */
	CHECK_I64(atomic_lowering_aborts(wide_ir, 4), 1);

	/* The same functions are selected on the CPUs that have the instructions. */
	CHECK_I64(atomic_lowering_aborts(word_ir, 4), 0);
	CHECK_I64(atomic_lowering_aborts(byte_ir, 4), 0);
	CHECK_I64(atomic_lowering_aborts(compare_ir, 5), 0);
}

/* Checks atomic8 586 isel: each kind of 8-byte atomic access is the values moved into slots, one expansion, and the old value read back; a 486 module that has one is a broken invariant. */
static void
test_atomic8_586_isel(void)
{
	static const char *const load_ir[] = {
		"func $f global (i32 v1) -> i64 {",
		"b0:",
		"  v2 = atomic.load.i64 [v1] seq_cst",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const load_expected[] = {
		"0: MOV v2.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV [s0+0].4, v2.4",
		"1: ATOMIC8 $0, [s0+0].4, [s1+0].4",
		"1: MOV v0.4, [s1+0].4",
		"1: MOV v1.4, [s1+4].4",
		"1: MOV %eax.4, v0.4",
		"1: MOV %edx.4, v1.4",
		"1: RET mask=3",
		NULL
	};
	static const char *const store_ir[] = {
		"func $f global (i32 v1, i64 v2) -> i32 {",
		"b0:",
		"  atomic.store.i64 [v1], v2 relaxed",
		"  atomic.store.i64 [v1], v2 release",
		"  atomic.store.i64 [v1], v2 seq_cst",
		"  atomic.store.i64 [v1], 5 seq_cst",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const store_expected[] = {
		"0: MOV v2.4, [%ebp+8].4",
		"0: MOV v0.4, [%ebp+12].4",
		"0: MOV v1.4, [%ebp+16].4",
		"0: JMP b1",
		"1: MOV [s0+0].4, v2.4",
		"1: MOV [s1+0].4, v0.4",
		"1: MOV [s1+4].4, v1.4",
		"1: ATOMIC8 $1, [s0+0].4, [s1+0].4",
		"1: MOV [s2+0].4, v2.4",
		"1: MOV [s3+0].4, v0.4",
		"1: MOV [s3+4].4, v1.4",
		"1: ATOMIC8 $1, [s2+0].4, [s3+0].4",
		"1: MOV [s4+0].4, v2.4",
		"1: MOV [s5+0].4, v0.4",
		"1: MOV [s5+4].4, v1.4",
		"1: ATOMIC8 $2, [s4+0].4, [s5+0].4",
		"1: MOV [s6+0].4, v2.4",
		"1: MOV [s7+0].4, $5",
		"1: MOV [s7+4].4, $0",
		"1: ATOMIC8 $2, [s6+0].4, [s7+0].4",
		"1: MOV %eax.4, $0",
		"1: RET mask=1",
		NULL
	};
	static const char *const rmw_ir[] = {
		"func $f global (i32 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.xchg.i64 [v1], v2 seq_cst",
		"  v4 = atomic.rmw.add.i64 [v1], v2 seq_cst",
		"  v5 = atomic.rmw.sub.i64 [v1], v2 seq_cst",
		"  v6 = atomic.rmw.and.i64 [v1], v2 seq_cst",
		"  v7 = atomic.rmw.or.i64 [v1], v2 seq_cst",
		"  v8 = atomic.rmw.xor.i64 [v1], 7 seq_cst",
		"  ret v8",
		"}",
		NULL
	};
	static const char *const rmw_expected[] = {
		"0: MOV v14.4, [%ebp+8].4",
		"0: MOV v0.4, [%ebp+12].4",
		"0: MOV v1.4, [%ebp+16].4",
		"0: JMP b1",
		"1: MOV [s0+0].4, v14.4",
		"1: MOV [s1+0].4, v0.4",
		"1: MOV [s1+4].4, v1.4",
		"1: ATOMIC8 $2, [s0+0].4, [s1+0].4, [s2+0].4",
		"1: MOV v2.4, [s2+0].4",
		"1: MOV v3.4, [s2+4].4",
		"1: MOV [s3+0].4, v14.4",
		"1: MOV [s4+0].4, v0.4",
		"1: MOV [s4+4].4, v1.4",
		"1: ATOMIC8 $3, [s3+0].4, [s4+0].4, [s5+0].4",
		"1: MOV v4.4, [s5+0].4",
		"1: MOV v5.4, [s5+4].4",
		"1: MOV [s6+0].4, v14.4",
		"1: MOV [s7+0].4, v0.4",
		"1: MOV [s7+4].4, v1.4",
		"1: ATOMIC8 $4, [s6+0].4, [s7+0].4, [s8+0].4",
		"1: MOV v6.4, [s8+0].4",
		"1: MOV v7.4, [s8+4].4",
		"1: MOV [s9+0].4, v14.4",
		"1: MOV [s10+0].4, v0.4",
		"1: MOV [s10+4].4, v1.4",
		"1: ATOMIC8 $5, [s9+0].4, [s10+0].4, [s11+0].4",
		"1: MOV v8.4, [s11+0].4",
		"1: MOV v9.4, [s11+4].4",
		"1: MOV [s12+0].4, v14.4",
		"1: MOV [s13+0].4, v0.4",
		"1: MOV [s13+4].4, v1.4",
		"1: ATOMIC8 $6, [s12+0].4, [s13+0].4, [s14+0].4",
		"1: MOV v10.4, [s14+0].4",
		"1: MOV v11.4, [s14+4].4",
		"1: MOV [s15+0].4, v14.4",
		"1: MOV [s16+0].4, $7",
		"1: MOV [s16+4].4, $0",
		"1: ATOMIC8 $7, [s15+0].4, [s16+0].4, [s17+0].4",
		"1: MOV v12.4, [s17+0].4",
		"1: MOV v13.4, [s17+4].4",
		"1: MOV %eax.4, v12.4",
		"1: MOV %edx.4, v13.4",
		"1: RET mask=3",
		NULL
	};
	static const char *const compare_ir[] = {
		"func $f global (i32 v1, i32 v2, i64 v3) -> i32 {",
		"b0:",
		"  v4 = cmpxchg.i64 [v1], [v2], v3 seq_cst seq_cst",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const compare_expected[] = {
		"0: MOV v2.4, [%ebp+8].4",
		"0: MOV v3.4, [%ebp+12].4",
		"0: MOV v0.4, [%ebp+16].4",
		"0: MOV v1.4, [%ebp+20].4",
		"0: JMP b1",
		"1: MOV [s0+0].4, v2.4",
		"1: MOV [s0+4].4, v3.4",
		"1: MOV [s1+0].4, v0.4",
		"1: MOV [s1+4].4, v1.4",
		"1: ATOMIC8 $8, [s0+0].4, [s1+0].4, [s2+0].4",
		"1: MOV v4.4, [s2+0].4",
		"1: MOV %eax.4, v4.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const wide_ir[] = {
		"func $f global (i32 v1) -> i64 {",
		"b0:",
		"  v2 = atomic.load.i64 [v1] seq_cst",
		"  ret v2",
		"}",
		NULL
	};

	/* A 586 and a 686 select the same code; the 586 is where CMPXCHG8B is. */
	fixture_level = 5;
	expect_function_with("8-byte atomic load, 586", load_ir, "f", 0, 0, load_expected);
	expect_function_with("8-byte atomic stores, 586", store_ir, "f", 0, 0, store_expected);
	expect_function_with("8-byte atomic read-modify-writes, 586", rmw_ir, "f", 0, 0, rmw_expected);
	expect_function_with("8-byte compare and exchange, 586", compare_ir, "f", 0, 0, compare_expected);
	fixture_level = 6;
	expect_function_with("8-byte atomic load, 686", load_ir, "f", 0, 0, load_expected);
	expect_function_with("8-byte compare and exchange, 686", compare_ir, "f", 0, 0, compare_expected);

	/* Software floating point does not change the selection; the text writer chooses the load. */
	fixture_level = 5;
	expect_function_with("8-byte atomic load, soft float", load_ir, "f", 1, 0, load_expected);
	fixture_level = 0;

	/* A module of a 486 has no instruction for 8 bytes, so such an access there is a broken invariant, as in a 386. */
	CHECK_I64(atomic_lowering_aborts(wide_ir, 4), 1);
	CHECK_I64(atomic_lowering_aborts(wide_ir, 0), 1);
	CHECK_I64(atomic_lowering_aborts(wide_ir, 5), 0);
	CHECK_I64(atomic_lowering_aborts(wide_ir, 6), 0);
}

/* Counts the byte operands of a function that are in a register without a byte form. */
static unsigned
count_bad_byte_registers(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned operand_number;
	unsigned count;

	/* Every register operand of one byte must be al, cl, dl or bl. */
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
				if (inst->op[operand_number].kind != CG_OPD_REG || inst->op[operand_number].size != 1)
					continue;

				if (inst->op[operand_number].u.reg == I386_ESI || inst->op[operand_number].u.reg == I386_EDI ||
				    inst->op[operand_number].u.reg == I386_EBP || inst->op[operand_number].u.reg == I386_ESP)
					count++;
			}
		}
	}

	/* Succeeded: how many. */
	return count;
}

/* Tells whether the allocation made a frame slot for a spilled register: 1 or 0. */
static int
atomic_function_has_spill(
	const struct cg_func *func)
{
	uint32_t slot_number;

	/* A slot the allocator made for a spill is marked. */
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		if (cg_slot_at(func, slot_number)->is_spill)
			return 1;
	}

	return 0;
}

/* Checks atomic pic ops: in the table of position-independent code, where only eax, ecx and edx are allocated and esi and edi are the scratch registers of the spills, a byte of an atomic operation is still in a register that has a byte form. */
static void
test_atomic_pic_ops(void)
{
	static const char *const pressure_ir[] = {
		"func $f global (i32 v1, i8 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8) -> i32 {",
		"b0:",
		"  v9 = mul.i32 v3, v4",
		"  v10 = mul.i32 v5, v6",
		"  v11 = mul.i32 v7, v8",
		"  v12 = xor.i32 v3, v8",
		"  v13 = atomic.rmw.and.i8 [v1], v2 seq_cst",
		"  v14 = atomic.rmw.add.i8 [v1], v2 seq_cst",
		"  v15 = atomic.rmw.or.i8 [v1], v2 seq_cst",
		"  v16 = cmpxchg.i8 [v1], [v1], v2 seq_cst seq_cst",
		"  v17 = zext.i32.i8 v13",
		"  v18 = zext.i32.i8 v14",
		"  v19 = add.i32 v9, v10",
		"  v20 = add.i32 v19, v11",
		"  v21 = add.i32 v20, v12",
		"  v22 = add.i32 v21, v17",
		"  v23 = add.i32 v22, v18",
		"  v24 = add.i32 v23, v16",
		"  v25 = add.i32 v24, v3",
		"  v26 = add.i32 v25, v4",
		"  v27 = add.i32 v26, v5",
		"  v28 = add.i32 v27, v6",
		"  v29 = add.i32 v28, v7",
		"  v31 = zext.i32.i8 v15",
		"  v30 = add.i32 v29, v31",
		"  ret v30",
		"}",
		NULL
	};
	unsigned pic;
	struct fixture fx;
	int status;

	/* The same function in both tables: the one with ebx free and the one that keeps it. */
	for (pic = 0;
	     pic < 2;
	     pic++) {
		fixture_pic = (int)pic;
		fixture_level = 4;
		fixture_parse(&fx, pressure_ir, 0);
		if (fx.parsed)
			fixture_lower(&fx, "f");

		if (fx.lowered) {
			status = cg_allocate(&fx.func, cg_target_ops_for_module(&fx.module), 0, &fx.diag);
			CHECK_I64(status, 0);
			i386_finish_frame(&fx.func);
			status = cg_verify(&fx.func, cg_target_ops_for_module(&fx.module), 1, &fx.diag);
			CHECK_I64(status, 0);
			if (status != 0)
				show_log(fx.log);

			CHECK_U64(count_virtual_registers(&fx.func), 0);

			/* The function really spilled, and no byte is in a register without a byte form. */
			CHECK_U64(atomic_function_has_spill(&fx.func), 1);
			CHECK_U64(count_bad_byte_registers(&fx.func), 0);
		}

		fixture_close(&fx);
	}

	fixture_pic = 0;
	fixture_level = 0;
}

/* Checks every ir opcode covered: every IR operation but the ones named here has a lowering test. */
static void
test_every_ir_opcode_covered(void)
{
	unsigned op;
	int excluded;

	/* The floating operations are lowered by the x87 and software-float code, which is tested apart; the bit rotation pass makes rotl only for x86_64 and arm64. */
	for (op = 0;
	     op <= IR_UNREACHABLE;
	     op++) {
		excluded = 0;
		switch ((enum ir_op)op) {
		case IR_FRAMEADDR:
		case IR_RETADDR:
		case IR_MULHU:
		case IR_MULHS:
		case IR_ROTL:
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
 * A small machine that runs the MIR of a function, before allocation or after
 * allocation and frame layout.
 *
 * Its instructions follow the Intel manual, not the selection: the flags an
 * addition, a subtraction with borrow or a negation leaves, what a double
 * shift moves, which part of a register a byte or a half write changes, how a
 * condition reads the flags, which registers have a byte form, what a push, a
 * pop, a call and a return do to the stack pointer, and how the x87 stack
 * holds a value.  The tests below run the lowered form of an IR function on
 * many inputs and compare the result with what C computes for the same
 * operation, which is the check that the sequences of the selection (carry
 * chains, double shifts, comparisons by borrow, the extensions, the stack
 * arguments, the hidden pointer of an aggregate result, the frame) mean what
 * the IR says.
 *
 * A call runs the function it names: another function of the module, lowered
 * and, in the framed form, allocated and given its frame in the same way, or
 * a function of C that follows the calling convention by hand.  Every
 * function that returns is checked to leave ebx, esi, edi, ebp and the stack
 * pointer as the convention requires, and every call is checked to happen
 * with the stack pointer a multiple of 16.
 *
 * Values referenced: [SDM2] Vol.2 ADD, ADC, SUB, SBB, CMP, NEG, SHLD, SHRD, SETcc, CDQ, IDIV, DIV,
 * PUSH, POP, CALL, RET, LEA, FLD, FSTP; [SDM1] Vol.1 appendix B "EFLAGS Condition Codes";
 * [I386ABI] 2.2 (the stack frame, passing parameters, returning values).
 */

/* How many functions and how many runs of them the semantic tests have made; main reports them and checks that they ran. */
static unsigned long semantic_functions;
static unsigned long semantic_runs;

/* The size of the machine's memory and where its parts are: data, symbols, frame slots, the stack and the arguments of the outermost function. */
#define MACHINE_MEMORY		0x10000U
#define MACHINE_LOW		0x1000U
#define MACHINE_POINTER		0x2000U
#define MACHINE_POINTER_SECOND	0x2400U
#define MACHINE_SYMBOLS		0x2800U
#define MACHINE_SYMBOL_SIZE	0x40U
#define MACHINE_SYMBOL_LIMIT	128U
#define MACHINE_GOT		0x4800U
#define MACHINE_TLS_GOT		0x4a00U
#define MACHINE_TLS_PAIRS	0x4c00U
#define MACHINE_SLOTS		0x5000U
#define MACHINE_SLOT_AREA	0x800U
#define MACHINE_SLOT_LIMIT	64U
#define MACHINE_DEPTH		6U
#define MACHINE_TP		0x8800U
#define MACHINE_TLS_STEP	0x40U
#define MACHINE_TLS_LIMIT	32U
#define MACHINE_STACK_LOW	0x9000U
#define MACHINE_ARGS		0xe000U
#define MACHINE_REGISTERS	1024U
#define MACHINE_STEPS		400000UL
#define MACHINE_RETURN		0x0badf00dUL
#define MACHINE_FP_DEPTH	8U
#define MACHINE_GAP		0x200U

/* The most functions one program holds: the function under test and the ones it calls. */
#define PROGRAM_FUNCS		4U

/* One function of a program: its name in the module and its machine function, in the form the program runs. */
struct program_func {
	const char *name;
	struct cg_func func;
};

/*
 * The functions of one module in machine form.
 *
 * A call the machine runs is looked up here by the name of its symbol; a
 * name that is not here is a function of C the machine itself provides.  The
 * module and its arena belong to the fixture.
 */
struct program {
	struct fixture fx;
	struct program_func funcs[PROGRAM_FUNCS];
	unsigned count;
};

/* The state of the machine: registers by register number, the arithmetic flags, the memory, the x87 stack and the bookkeeping of the functions that are running. */
struct machine {
	uint32_t reg[MACHINE_REGISTERS];
	unsigned carry;
	unsigned zero;
	unsigned sign;
	unsigned overflow;
	unsigned char memory[MACHINE_MEMORY];
	int failed;
	const char *why;
	const struct program *program;
	int framed;
	uint32_t skew;				/* how far the outermost function's arguments are above a multiple of 16: 0, 4, 8 or 12 */
	uint64_t state;
	unsigned long steps;
	unsigned depth;
	uint32_t slot_address[MACHINE_DEPTH][MACHINE_SLOT_LIMIT];
	uint32_t ret_pop;
	double fp[MACHINE_FP_DEPTH];
	unsigned fp_depth;
	int pic;			/* the code is position independent: the symbols are reached from the table whose start ebx holds */
};

/* Finds a function of a program by name: its entry, or NULL for a function the machine itself provides. */
static const struct program_func *
program_find(
	const struct program *program,
	const char *name)
{
	unsigned number;

	/* The names are compared one by one. */
	for (number = 0;
	     number < program->count;
	     number++) {
		if (strcmp(program->funcs[number].name, name) == 0)
			return &program->funcs[number];
	}

	/* Not here. */
	return NULL;
}

/* Records that the code under test did something no machine allows; the first reason is the one kept. */
static void
machine_fail(
	struct machine *machine,
	const char *why)
{
	/* The first reason says what went wrong first. */
	if (machine->why == NULL)
		machine->why = why;

	machine->failed = 1;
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

/* Tells whether a register may be accessed with a size: a byte of esp, ebp, esi or edi has no name, and a register must be one the machine holds. */
static int
machine_register_ok(
	struct machine *machine,
	cg_reg reg,
	unsigned size)
{
	/* The register numbers the machine holds. */
	if (reg == CG_REG_NONE || reg >= MACHINE_REGISTERS) {
		machine_fail(machine, "register number out of range");
		return 0;
	}

	/* Only eax, ecx, edx and ebx have a byte form. */
	if (size == 1 && (reg == I386_ESP || reg == I386_EBP || reg == I386_ESI || reg == I386_EDI)) {
		machine_fail(machine, "byte access to a register without a byte form");
		return 0;
	}

	return 1;
}

/* Tells whether size bytes at an address are memory the machine has. */
static int
machine_memory_ok(
	struct machine *machine,
	uint32_t address,
	unsigned size)
{
	/* The first page is never mapped, and nothing is above the end. */
	if (address < MACHINE_LOW || (uint64_t)address + size > MACHINE_MEMORY) {
		machine_fail(machine, "access outside the memory");
		return 0;
	}

	return 1;
}

/* Reads size bytes of memory as a little-endian value. */
static uint32_t
machine_load(
	struct machine *machine,
	uint32_t address,
	unsigned size)
{
	uint32_t value;
	unsigned number;

	/* An access outside the memory is a mistake of the code under test. */
	if (!machine_memory_ok(machine, address, size))
		return 0;

	value = 0;
	for (number = 0;
	     number < size;
	     number++)
		value |= (uint32_t)machine->memory[address + number] << (8 * number);

	/* Succeeded: the value. */
	return value;
}

/* Writes size bytes of memory, the least significant byte first. */
static void
machine_store(
	struct machine *machine,
	uint32_t address,
	unsigned size,
	uint32_t value)
{
	unsigned number;

	/* An access outside the memory is a mistake of the code under test. */
	if (!machine_memory_ok(machine, address, size))
		return;

	for (number = 0;
	     number < size;
	     number++)
		machine->memory[address + number] = (unsigned char)(value >> (8 * number));
}

/* Returns the address of a symbol the code refers to: each symbol of the module has a range of its own. */
static uint32_t
machine_symbol_address(
	struct machine *machine,
	uint32_t symbol)
{
	/* The symbols are numbered from one. */
	if (symbol == 0 || symbol > MACHINE_SYMBOL_LIMIT) {
		machine_fail(machine, "symbol out of range");
		return 0;
	}

	return MACHINE_SYMBOLS + MACHINE_SYMBOL_SIZE * (symbol - 1);
}

/* Returns the number, from one, of a thread-local symbol among the thread-local symbols of the module in the order they were met, or 0 after a failure. */
static unsigned
machine_tls_number(
	struct machine *machine,
	uint32_t symbol)
{
	const struct ir_module *module;
	unsigned number;
	uint32_t index;

	/* The symbols are numbered from one in the operand. */
	if (machine->program == NULL || symbol == 0 || symbol > ir_symbol_count(&machine->program->fx.module)) {
		machine_fail(machine, "thread-local symbol out of range");
		return 0;
	}

	/* Counts the thread-local symbols up to this one. */
	module = &machine->program->fx.module;
	number = 0;
	for (index = 0;
	     index < symbol;
	     index++) {
		if (ir_symbol_at(module, index)->thread_local)
			number++;
	}

	if (!ir_symbol_at(module, symbol - 1)->thread_local || number > MACHINE_TLS_LIMIT) {
		machine_fail(machine, "symbol that is not thread-local or out of range");
		return 0;
	}

	return number;
}

/* Returns the byte address of the memory operand of an instruction: a frame slot, a symbol or a base register, an index, and the displacement. */
static uint32_t
machine_address(
	struct machine *machine,
	const struct cg_operand *operand)
{
	uint32_t address;
	unsigned number;

	/* The word at %gs:0 is the thread pointer's own address: the segment's base plus the displacement. */
	if (operand->u.mem.slot < 0 && operand->u.mem.symbol == 0 && operand->u.mem.ref == CG_REF_TLS_LE) {
		if (operand->u.mem.base != CG_REG_NONE || operand->u.mem.index != CG_REG_NONE) {
			machine_fail(machine, "thread pointer reference with a register");
			return 0;
		}

		return MACHINE_TP + (uint32_t)operand->u.mem.disp;
	}

	/* A frame slot, a symbol or a base register is where the address starts. */
	address = 0;
	if (operand->u.mem.slot >= 0) {
		if ((uint32_t)operand->u.mem.slot >= MACHINE_SLOT_LIMIT) {
			machine_fail(machine, "slot out of range");
			return 0;
		}

		address = machine->slot_address[machine->depth][operand->u.mem.slot];
	} else if (operand->u.mem.symbol != 0 && operand->u.mem.ref == CG_REF_TLS_GD) {
		/* General-dynamic: the pair of words of the symbol is in the table, named from the table's start that ebx holds, as the index of an operand with no base. */
		if (operand->u.mem.base != CG_REG_NONE || operand->u.mem.index != I386_EBX || operand->u.mem.scale != 1) {
			machine_fail(machine, "general-dynamic pair named other than by ebx as the index");
			return 0;
		}

		if (!machine->pic || machine->reg[I386_EBX] != MACHINE_GOT) {
			machine_fail(machine, "general-dynamic pair named without the table's start in ebx");
			return 0;
		}

		number = machine_tls_number(machine, operand->u.mem.symbol);
		if (number == 0)
			return 0;

		/* The field is the distance of the pair from the table's start; ebx is added below. */
		address = MACHINE_TLS_PAIRS + 8U * (number - 1U) - MACHINE_GOT;
	} else if (operand->u.mem.symbol != 0 && (operand->u.mem.ref == CG_REF_TLS_LE || operand->u.mem.ref == CG_REF_TLS_IE)) {
		/* A thread-local symbol is a negative offset from the thread pointer (variant II), the same for every thread. */
		number = machine_tls_number(machine, operand->u.mem.symbol);
		if (number == 0)
			return 0;

		if (operand->u.mem.ref == CG_REF_TLS_LE) {
			/* Local-exec: the offset is a constant, which an instruction adds to a register. */
			if (operand->u.mem.base == CG_REG_NONE) {
				machine_fail(machine, "local-exec offset without a register");
				return 0;
			}

			address = 0U - MACHINE_TLS_STEP * number;
		} else {
			/* Initial-exec: the offset is in a word of the linker's, read by its absolute address. */
			if (operand->u.mem.base != CG_REG_NONE || operand->u.mem.index != CG_REG_NONE) {
				machine_fail(machine, "initial-exec word read through a register");
				return 0;
			}

			address = MACHINE_TLS_GOT + 4U * (number - 1U);
		}
	} else if (operand->u.mem.symbol != 0) {
		address = machine_symbol_address(machine, operand->u.mem.symbol);

		/* Position-independent code reaches a symbol as its distance from the table's start (the base register adds the start), or as the slot of the table that holds its address. */
		if (machine->pic) {
			if (operand->u.mem.base != I386_EBX) {
				machine_fail(machine, "symbol reached without the table's pointer in position-independent code");
				return 0;
			}

			if (operand->u.mem.ref == CG_REF_GOT)
				address = MACHINE_GOT + 4U * (operand->u.mem.symbol - 1U);
			else if (operand->u.mem.ref != CG_REF_PCREL) {
				machine_fail(machine, "symbol reference of a kind the machine does not have");
				return 0;
			}

			address -= MACHINE_GOT;
		}
	}

	if (operand->u.mem.base != CG_REG_NONE) {
		if (!machine_register_ok(machine, operand->u.mem.base, 4))
			return 0;

		address += machine->reg[operand->u.mem.base];
	}

	/* An index register is a long, scaled. */
	if (operand->u.mem.index != CG_REG_NONE) {
		if (!machine_register_ok(machine, operand->u.mem.index, 4))
			return 0;

		address += machine->reg[operand->u.mem.index] * operand->u.mem.scale;
	}

	address += (uint32_t)operand->u.mem.disp;

	/* Succeeded: the address. */
	return address;
}

/* Reads one operand of an instruction as an unsigned value of the operand's width; a symbol is its address. */
static uint32_t
machine_read(
	struct machine *machine,
	const struct cg_operand *operand)
{
	uint32_t value;

	/* A register holds its low bytes in the width of the access. */
	if (operand->kind == CG_OPD_REG) {
		if (!machine_register_ok(machine, operand->u.reg, operand->size))
			return 0;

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

	/* The address of a symbol is a constant of the link. */
	if (operand->kind == CG_OPD_SYM) {
		if (machine->pic) {
			machine_fail(machine, "absolute address of a symbol in position-independent code");
			return 0;
		}

		return machine_symbol_address(machine, operand->u.sym.symbol) + (uint32_t)operand->u.sym.addend;
	}

	/* Anything else is memory, little endian, at the sum of the parts of the address. */
	if (operand->kind != CG_OPD_MEM) {
		machine_fail(machine, "operand that cannot be read");
		return 0;
	}

	return machine_load(machine, machine_address(machine, operand), operand->size);
}

/* Writes one operand: a byte or half register write keeps the rest of the register. */
static void
machine_write(
	struct machine *machine,
	const struct cg_operand *operand,
	uint32_t value)
{
	/* A register write of a byte or a half leaves the upper bits as they were. */
	if (operand->kind == CG_OPD_REG) {
		if (!machine_register_ok(machine, operand->u.reg, operand->size))
			return;

		if (operand->size == 1)
			machine->reg[operand->u.reg] = (machine->reg[operand->u.reg] & 0xffffff00U) | (value & 0xffU);
		else if (operand->size == 2)
			machine->reg[operand->u.reg] = (machine->reg[operand->u.reg] & 0xffff0000U) | (value & 0xffffU);
		else
			machine->reg[operand->u.reg] = value;

		return;
	}

	/* Memory is little endian. */
	if (operand->kind != CG_OPD_MEM) {
		machine_fail(machine, "operand that cannot be written");
		return;
	}

	machine_store(machine, machine_address(machine, operand), operand->size, value);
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

/* Adds or subtracts two values of a width and sets the flags as that width does: the operands are moved to the top of a word, where the carry and the overflow of the word are those of the width. */
static uint32_t
machine_sized_add_sub(
	struct machine *machine,
	unsigned size,
	int subtract,
	uint32_t left,
	uint32_t right)
{
	uint32_t result;
	unsigned shift;

	/* A byte is moved up by 24 bits, a half by 16 and a word not at all. */
	shift = 32 - 8 * size;
	result = machine_add_sub(machine, subtract, left << shift, right << shift, 0);

	/* Succeeded: the result in the low bits. */
	return result >> shift;
}

/* Sets the flags a logical operation of a width leaves: no carry, no overflow, and the zero and sign of the result of that width. */
static void
machine_logic_flags(
	struct machine *machine,
	unsigned size,
	uint32_t result)
{
	/* The sign is the top bit of the width. */
	machine->carry = 0;
	machine->overflow = 0;
	machine_result_flags(machine, result << (32 - 8 * size));
}

/* Returns the double a 64-bit pattern holds. */
static double
machine_double(
	uint64_t bits)
{
	double value;

	/* The bytes are the double, as the x87 loads them. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* Returns the 64-bit pattern of a double. */
static uint64_t
machine_double_bits(
	double value)
{
	uint64_t bits;

	/* The bytes are the double, as the x87 stores them. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* Returns the float a 32-bit pattern holds, as a double. */
static double
machine_float(
	uint32_t bits)
{
	float value;

	/* The bytes are the float, as the x87 loads them. */
	memcpy(&value, &bits, sizeof(value));
	return (double)value;
}

/* Returns the 32-bit pattern of a float made from a double. */
static uint32_t
machine_float_bits(
	double value)
{
	float narrow;
	uint32_t bits;

	/* The store of a single rounds to the nearest. */
	narrow = (float)value;
	memcpy(&bits, &narrow, sizeof(bits));
	return bits;
}

/* Pushes a value on the x87 stack; a ninth value is a mistake of the code under test. */
static void
machine_fp_push(
	struct machine *machine,
	double value)
{
	/* The stack holds eight values. */
	if (machine->fp_depth >= MACHINE_FP_DEPTH) {
		machine_fail(machine, "x87 stack overflow");
		return;
	}

	machine->fp[machine->fp_depth] = value;
	machine->fp_depth++;
}

/* Pops the top of the x87 stack; popping an empty stack is a mistake of the code under test. */
static double
machine_fp_pop(
	struct machine *machine)
{
	/* There must be a value to take. */
	if (machine->fp_depth == 0) {
		machine_fail(machine, "x87 stack underflow");
		return 0.0;
	}

	machine->fp_depth--;
	return machine->fp[machine->fp_depth];
}

/* Reads the nth word of the arguments of a call that start at a base address. */
static uint32_t
machine_word(
	struct machine *machine,
	uint32_t base,
	unsigned number)
{
	/* The first argument is at the base and each word is four bytes on. */
	return machine_load(machine, base + 4 * number, 4);
}

/* Reads the 64-bit value that starts at the nth word of the arguments: the low word comes first. */
static uint64_t
machine_word64(
	struct machine *machine,
	uint32_t base,
	unsigned number)
{
	uint64_t low;
	uint64_t high;

	/* Little endian: the low word is at the lower address. */
	low = machine_word(machine, base, number);
	high = machine_word(machine, base, number + 1);
	return (high << 32) | low;
}

/* Sets the result registers of a function the machine provides: eax, and edx as given. */
static void
machine_result(
	struct machine *machine,
	uint64_t value,
	int wide)
{
	/* The caller-saved registers are destroyed by the call, and the result is where the convention puts it. */
	machine->reg[I386_EAX] = (uint32_t)value;
	machine->reg[I386_ECX] = machine_random(machine);
	if (wide)
		machine->reg[I386_EDX] = (uint32_t)(value >> 32);
	else
		machine->reg[I386_EDX] = machine_random(machine);
}

/* Returns the byte k of the aggregate a seed stands for: a value of the arguments of a test that is expanded to as many bytes as the aggregate has. */
static unsigned char
machine_aggregate_byte(
	uint64_t seed,
	unsigned k)
{
	/* The seed's bytes, each changed by the position so that no two bytes of one aggregate need be alike. */
	return (unsigned char)(((seed >> (8 * (k % 8))) + 37U * k + 11U) & 0xffU);
}

/*
 * Runs a function the machine provides, written in C by the rules of the calling convention: the arguments are read from the stack at the base and
 * the result goes to eax, to edx:eax or to the x87 stack.  The name chooses the function; one that is not known is a failure.
 */
static void
machine_host_function(
	struct machine *machine,
	const char *name,
	uint32_t base)
{
	uint64_t result;
	uint64_t a;
	uint64_t b;
	uint32_t pointer;
	uint32_t count;
	uint32_t sum;
	unsigned number;
	unsigned size;
	int wide;

	/* Most functions return one word; the ones that return two say so. */
	wide = 0;
	result = 0;
	machine->ret_pop = 0;

	if (strcmp(name, "sum3") == 0) {
		result = (uint32_t)(machine_word(machine, base, 0) + 2 * machine_word(machine, base, 1) + 3 * machine_word(machine, base, 2));
	} else if (strcmp(name, "word") == 0) {
		result = (uint32_t)(machine_word(machine, base, 0) + 1);
	} else if (strcmp(name, "wide") == 0) {
		result = machine_word64(machine, base, 0) + 5 * (uint64_t)machine_word(machine, base, 2);
		wide = 1;
	} else if (strcmp(name, "mix") == 0) {
		result = 3 * (uint64_t)machine_word(machine, base, 0) + machine_word64(machine, base, 1) + 5 * (uint64_t)machine_word(machine, base, 3);
		wide = 1;
	} else if (strcmp(name, "many") == 0) {
		sum = 0;
		for (number = 0;
		     number < 10;
		     number++)
			sum += (uint32_t)(number + 1) * machine_word(machine, base, number);

		result = sum;
	} else if (strcmp(name, "vsum") == 0) {
		/* The first argument is how many words follow it. */
		count = machine_word(machine, base, 0);
		sum = 0;
		for (number = 1;
		     number <= count && number < 16;
		     number++)
			sum += machine_word(machine, base, number);

		result = sum;
	} else if (strcmp(name, "vwide") == 0) {
		count = machine_word(machine, base, 0);
		a = 0;
		for (number = 0;
		     number < count && number < 8;
		     number++)
			a += machine_word64(machine, base, 1 + 2 * number);

		result = a;
		wide = 1;
	} else if (strcmp(name, "agg12") == 0) {
		/* A twelve-byte aggregate by value, then a word. */
		result = (uint32_t)(machine_word(machine, base, 0) + 2 * machine_word(machine, base, 1) + 3 * machine_word(machine, base, 2) + 4 * machine_word(machine, base, 3));
	} else if (strcmp(name, "agg5") == 0) {
		/* A five-byte aggregate takes two words; the word after it is the argument that follows. */
		sum = 0;
		for (number = 0;
		     number < 5;
		     number++)
			sum += (uint32_t)(number + 1) * machine_load(machine, base + number, 1);

		result = (uint32_t)(sum + 100 * machine_word(machine, base, 2));
	} else if (strcmp(name, "agg40") == 0) {
		/* A forty-byte aggregate by value, then a word. */
		sum = 0;
		for (number = 0;
		     number < 10;
		     number++)
			sum += (uint32_t)(number + 1) * machine_word(machine, base, number);

		result = (uint32_t)(sum + 1000 * machine_word(machine, base, 10));
	} else if (strcmp(name, "mkagg") == 0 || strcmp(name, "mkbig") == 0) {
		/* The first argument word is the address of the result, which the function pops: the aggregate is made from the second. */
		pointer = machine_word(machine, base, 0);
		size = 12;
		if (strcmp(name, "mkbig") == 0)
			size = 40;

		for (number = 0;
		     number < size / 4;
		     number++)
			machine_store(machine, pointer + 4 * number, 4, machine_word(machine, base, 1) * (uint32_t)(number + 1));

		result = pointer;
		machine->ret_pop = 4;
	} else if (strcmp(name, "cf") == 0) {
		/* A _Complex float comes back in edx:eax, the real part in eax: the real part is 3a + 1 and the imaginary part 5a + 2. */
		a = machine_word(machine, base, 0);
		result = ((uint64_t)(uint32_t)(5 * a + 2) << 32) | (uint32_t)(3 * a + 1);
		wide = 1;
	} else if (strcmp(name, "dsum") == 0) {
		/* Hard floating point: the result is on the x87 stack. */
		a = machine_word64(machine, base, 0);
		b = machine_word64(machine, base, 2);
		machine_fp_push(machine, machine_double(a) + machine_double(b));
	} else if (strcmp(name, "dmix") == 0) {
		machine_fp_push(machine, machine_float(machine_word(machine, base, 0)) + (double)(int32_t)machine_word(machine, base, 1) + machine_double(machine_word64(machine, base, 2)));
	} else if (strcmp(name, "fhalf") == 0) {
		machine_fp_push(machine, machine_float(machine_word(machine, base, 0)) / 2.0);
	} else if (strcmp(name, "sdsum") == 0) {
		/* Soft floating point: the result is edx:eax. */
		a = machine_word64(machine, base, 0);
		b = machine_word64(machine, base, 2);
		result = machine_double_bits(machine_double(a) + machine_double(b));
		wide = 1;
	} else if (strcmp(name, "sfhalf") == 0) {
		result = machine_float_bits(machine_float(machine_word(machine, base, 0)) / 2.0);
	} else if (strcmp(name, "memcpy") == 0) {
		/* The destination, the source and the count; the destination comes back. */
		pointer = machine_word(machine, base, 0);
		count = machine_word(machine, base, 2);
		for (number = 0;
		     number < count && !machine->failed;
		     number++)
			machine_store(machine, pointer + number, 1, machine_load(machine, machine_word(machine, base, 1) + number, 1));

		result = pointer;
	} else if (strcmp(name, "memset") == 0) {
		/* The destination, the byte and the count; the destination comes back. */
		pointer = machine_word(machine, base, 0);
		count = machine_word(machine, base, 2);
		for (number = 0;
		     number < count && !machine->failed;
		     number++)
			machine_store(machine, pointer + number, 1, machine_word(machine, base, 1) & 0xffU);

		result = pointer;
	} else {
		printf("  the machine has no function %s\n", name);
		machine_fail(machine, "call of a function the machine does not have");
		return;
	}

	machine_result(machine, result, wide);
}

static void machine_call(struct machine *machine, const struct cg_inst *inst);
/*
 * Runs an I386_ATOMIC8 in one thread: the addresses and the values are in the slots of its operands, and what the expansion
 * leaves in eax, ecx, edx, ebx and esi is unspecified, so they are filled with values that would show a use of them.
 */
static void
machine_atomic8(
	struct machine *machine,
	const struct cg_inst *inst)
{
	uint32_t addresses;
	uint32_t object;
	uint32_t expected_at;
	uint32_t value_at;
	uint32_t result_at;
	uint64_t old;
	uint64_t value;
	uint64_t expected;
	uint64_t updated;
	int64_t kind;

	kind = inst->op[0].u.imm;
	addresses = machine_address(machine, &inst->op[1]);
	object = machine_load(machine, addresses, 4);
	old = (uint64_t)machine_load(machine, object, 4) | ((uint64_t)machine_load(machine, object + 4, 4) << 32);
	value = 0;
	result_at = 0;

	/* The value is in the slot of the second operand, except for a load. */
	if (kind != 0) {
		value_at = machine_address(machine, &inst->op[2]);
		value = (uint64_t)machine_load(machine, value_at, 4) | ((uint64_t)machine_load(machine, value_at + 4, 4) << 32);
	}

	/* The result slot is the last operand of every kind that has one. */
	if (kind == 0)
		result_at = machine_address(machine, &inst->op[2]);
	else if (inst->operand_count == 4)
		result_at = machine_address(machine, &inst->op[3]);

	/* Makes the new value of the object, and the result. */
	updated = old;
	switch (kind) {
	case 0:
		break;

	case 1:
	case 2:
		updated = value;
		break;

	case 3:
		updated = old + value;
		break;

	case 4:
		updated = old - value;
		break;

	case 5:
		updated = old & value;
		break;

	case 6:
		updated = old | value;
		break;

	case 7:
		updated = old ^ value;
		break;

	case 8:
		/* The expected object is named by the second word of the addresses; a failure writes what the object held back to it. */
		expected_at = machine_load(machine, addresses + 4, 4);
		expected = (uint64_t)machine_load(machine, expected_at, 4) | ((uint64_t)machine_load(machine, expected_at + 4, 4) << 32);
		if (expected == old) {
			updated = value;
			machine_store(machine, result_at, 4, 1);
		} else {
			machine_store(machine, expected_at, 4, (uint32_t)old);
			machine_store(machine, expected_at + 4, 4, (uint32_t)(old >> 32));
			machine_store(machine, result_at, 4, 0);
		}
		break;

	default:
		machine_fail(machine, "atomic access of a kind that does not exist");
		return;
	}

	machine_store(machine, object, 4, (uint32_t)updated);
	machine_store(machine, object + 4, 4, (uint32_t)(updated >> 32));

	/* The old value is the result of everything but a store and a compare and exchange. */
	if (kind != 1 && kind != 8 && result_at != 0) {
		machine_store(machine, result_at, 4, (uint32_t)old);
		machine_store(machine, result_at + 4, 4, (uint32_t)(old >> 32));
	}

	/* The registers it uses hold anything afterwards; ebx and esi are saved by the prologue of a function that has one, and the table pointer of position-independent code is restored by the expansion. */
	machine->reg[I386_EAX] = machine_random(machine);
	machine->reg[I386_ECX] = machine_random(machine);
	machine->reg[I386_EDX] = machine_random(machine);
	if (machine->framed) {
		machine->reg[I386_ESI] = machine_random(machine);
		if (!machine->pic)
			machine->reg[I386_EBX] = machine_random(machine);
	}
}

static void machine_tls_get_addr(struct machine *machine);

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
		machine->ret_pop = 0;
		return 0;

	case I386_RET_POP:
		machine->ret_pop = (uint32_t)inst->op[0].u.imm;
		return 0;

	case I386_LEA:
		machine_write(machine, &inst->op[0], machine_address(machine, &inst->op[1]));
		break;

	case I386_PUSH:
		result = machine_read(machine, &inst->op[0]);
		machine->reg[I386_ESP] -= 4;
		machine_store(machine, machine->reg[I386_ESP], 4, result);
		break;

	case I386_POP:
		result = machine_load(machine, machine->reg[I386_ESP], 4);
		machine->reg[I386_ESP] += 4;
		machine_write(machine, &inst->op[0], result);
		break;

	case I386_SP_ADJUST:
		machine->reg[I386_ESP] += (uint32_t)inst->op[0].u.imm;
		break;

	case I386_CALL:
		machine_call(machine, inst);
		break;

	case I386_GOT_BASE:
		/* The start of the global offset table, wherever the code is. */
		machine_write(machine, &inst->op[0], MACHINE_GOT);
		break;

	case I386_XCHG:
		/* The register and the memory trade places; the flags are not touched. */
		if (inst->op[0].kind != CG_OPD_REG || inst->op[1].kind != CG_OPD_MEM || inst->op[0].size != inst->op[1].size) {
			machine_fail(machine, "exchange of operands that are not a register and a memory of one width");
			break;
		}

		left = machine_read(machine, &inst->op[0]);
		right = machine_read(machine, &inst->op[1]);
		machine_write(machine, &inst->op[0], right);
		machine_write(machine, &inst->op[1], left);
		break;

	case I386_LOCK_XADD:
		/* The memory becomes the sum, the register the old memory, and the flags those of the addition. */
		if (inst->op[0].kind != CG_OPD_REG || inst->op[1].kind != CG_OPD_MEM || inst->op[0].size != inst->op[1].size) {
			machine_fail(machine, "exchange and add of operands that are not a register and a memory of one width");
			break;
		}

		left = machine_read(machine, &inst->op[0]);
		right = machine_read(machine, &inst->op[1]);
		result = machine_sized_add_sub(machine, inst->op[0].size, 0, right, left);
		machine_write(machine, &inst->op[0], right);
		machine_write(machine, &inst->op[1], result);
		break;

	case I386_LOCK_CMPXCHG:
		/* The accumulator is compared with the memory by a subtraction that sets the flags; when equal the new value is stored, and when not the accumulator takes the memory. */
		if (inst->op[0].kind != CG_OPD_REG || inst->op[0].u.reg != I386_EAX || inst->op[1].kind != CG_OPD_REG || inst->op[2].kind != CG_OPD_MEM ||
		    inst->op[0].size != inst->op[2].size || inst->op[1].size != inst->op[2].size) {
			machine_fail(machine, "compare and exchange of operands that are not eax, a register and a memory of one width");
			break;
		}

		left = machine_read(machine, &inst->op[0]);
		right = machine_read(machine, &inst->op[2]);
		(void)machine_sized_add_sub(machine, inst->op[0].size, 1, left, right);
		if (left == right)
			machine_write(machine, &inst->op[2], machine_read(machine, &inst->op[1]));
		else
			machine_write(machine, &inst->op[0], right);
		break;

	case I386_ATOMIC8:
		machine_atomic8(machine, inst);
		break;

	case I386_LOCK_ARITH:
		/* The memory takes the result of the operation the third operand names, and the flags are those of a logical operation. */
		if (inst->op[0].kind != CG_OPD_MEM || (inst->op[1].kind == CG_OPD_REG && inst->op[1].size != inst->op[0].size)) {
			machine_fail(machine, "locked operation on operands that are not a memory and a register or a constant of one width");
			break;
		}

		left = machine_read(machine, &inst->op[0]);
		right = machine_read(machine, &inst->op[1]);
		if (inst->op[2].u.imm == I386_AND) {
			result = left & right;
		} else if (inst->op[2].u.imm == I386_OR) {
			result = left | right;
		} else if (inst->op[2].u.imm == I386_XOR) {
			result = left ^ right;
		} else {
			machine_fail(machine, "locked operation that is not and, or or xor");
			break;
		}

		machine_logic_flags(machine, inst->op[0].size, result);
		machine_write(machine, &inst->op[0], result);
		break;

	case I386_FLD:
		/* A single or a double from memory is widened to the register's own width, which is at least a double here. */
		if (inst->op[0].size == 4)
			machine_fp_push(machine, machine_float(machine_read(machine, &inst->op[0])));
		else
			machine_fp_push(machine, machine_double((uint64_t)machine_load(machine, machine_address(machine, &inst->op[0]), 4) | ((uint64_t)machine_load(machine, machine_address(machine, &inst->op[0]) + 4, 4) << 32)));
		break;

	case I386_FSTP:
		/* The top of the stack is rounded to a single or kept as a double on its way to memory. */
		if (inst->op[0].size == 4) {
			machine_write(machine, &inst->op[0], machine_float_bits(machine_fp_pop(machine)));
		} else {
			wide = machine_double_bits(machine_fp_pop(machine));
			machine_store(machine, machine_address(machine, &inst->op[0]), 4, (uint32_t)wide);
			machine_store(machine, machine_address(machine, &inst->op[0]) + 4, 4, (uint32_t)(wide >> 32));
		}
		break;

	case I386_FPOP:
		(void)machine_fp_pop(machine);
		break;

	default:
		printf("  the machine has no semantics for %s\n", opcode_names[inst->opcode]);
		machine_fail(machine, "instruction the machine does not have");
		break;
	}

	/* Succeeded: the next instruction. */
	return 1;
}

static void machine_invoke(struct machine *machine, const struct cg_func *func, uint32_t args_base);

/* Runs the function that finds a thread-local block: the symbol's pair of words is at the address in eax, the executable's block starts at the thread pointer. */
static void
machine_tls_get_addr(
	struct machine *machine)
{
	uint32_t pair;
	uint32_t module_number;
	uint32_t offset;

	/* The stub the PLT enters needs the table's start in ebx. */
	if (!machine->pic || machine->reg[I386_EBX] != MACHINE_GOT) {
		machine_fail(machine, "call through the PLT without the table's start in ebx");
		return;
	}

	/* The argument is the address of one of the pairs. */
	pair = machine->reg[I386_EAX];
	if (pair < MACHINE_TLS_PAIRS || pair >= MACHINE_TLS_PAIRS + 8U * MACHINE_TLS_LIMIT || (pair - MACHINE_TLS_PAIRS) % 8U != 0) {
		machine_fail(machine, "thread-local lookup of an address that is no pair of words");
		return;
	}

	module_number = machine_load(machine, pair, 4);
	offset = machine_load(machine, pair + 4U, 4);
	if (module_number != 1) {
		machine_fail(machine, "thread-local lookup of a module that is not the executable");
		return;
	}

	/* The result is in eax, and the caller-saved registers are destroyed. */
	machine->ret_pop = 0;
	machine_result(machine, (uint32_t)(MACHINE_TP + offset), 0);
}

/* Runs a call instruction: the function it names (a function of the program or one the machine provides) is run on the arguments at the stack pointer. */
static void
machine_call(
	struct machine *machine,
	const struct cg_inst *inst)
{
	const struct program_func *callee;
	const struct ir_symbol *symbol;
	uint32_t args_base;
	uint32_t stack_bytes;
	uint32_t address;
	uint32_t number;
	uint32_t index;

	/* A function entered with its arguments at a multiple of 16 calls with the stack pointer at one; a skewed entry keeps its skew. */
	if ((machine->reg[I386_ESP] & 15U) != machine->skew) {
		machine_fail(machine, "stack pointer is not where the entry's alignment puts it at a call");
		return;
	}

	if (machine->program == NULL) {
		machine_fail(machine, "call in a machine without a program");
		return;
	}

	/* A call through the PLT enters a stub that jumps through a slot named from ebx, which must hold the table's start. */
	if (inst->op[0].kind == CG_OPD_SYM && inst->op[0].u.sym.ref == CG_REF_CALL && machine->pic && machine->reg[I386_EBX] != MACHINE_GOT) {
		machine_fail(machine, "call through the PLT without the table's start in ebx");
		return;
	}

	/* The call that finds a thread-local block goes through the PLT, reads the address of a symbol's pair of words in eax and returns the block's address in eax. */
	if (inst->op[0].kind == CG_OPD_MEM && inst->op[0].u.mem.symbol == 0 && inst->op[0].u.mem.ref == CG_REF_TLS_GD) {
		machine_tls_get_addr(machine);
		return;
	}

	args_base = machine->reg[I386_ESP];
	stack_bytes = (uint32_t)inst->op[1].u.imm;

	/* The callee is a symbol, or an address in a register that is the address of a symbol. */
	if (inst->op[0].kind == CG_OPD_SYM) {
		index = inst->op[0].u.sym.symbol - 1;
	} else {
		address = machine_read(machine, &inst->op[0]);
		if (address < MACHINE_SYMBOLS || (address - MACHINE_SYMBOLS) % MACHINE_SYMBOL_SIZE != 0) {
			machine_fail(machine, "indirect call to an address that is no function");
			return;
		}

		index = (address - MACHINE_SYMBOLS) / MACHINE_SYMBOL_SIZE;
	}

	if (machine->failed)
		return;

	if (index >= ir_symbol_count(&machine->program->fx.module)) {
		machine_fail(machine, "call of a symbol the module does not have");
		return;
	}

	/* A function of the program is run as it is; any other is one the machine provides. */
	symbol = ir_symbol_at(&machine->program->fx.module, index);
	callee = program_find(machine->program, symbol->name);
	if (callee != NULL)
		machine_invoke(machine, &callee->func, args_base);
	else
		machine_host_function(machine, symbol->name, args_base);

	if (machine->failed)
		return;

	/* The callee has popped what it was to pop (the return address and, for an aggregate result, the hidden pointer). */
	machine->reg[I386_ESP] = args_base + machine->ret_pop;

	/* The arguments belong to the callee, which may have changed them: the code after the call must not rely on them. */
	for (number = 0;
	     number < stack_bytes / 4;
	     number++)
		machine_store(machine, args_base + 4 * number, 4, machine_random(machine));
}

/* Gives each slot of a function that is not yet resolved an address of its own in the area of the current depth. */
static void
machine_place_slots(
	struct machine *machine,
	const struct cg_func *func)
{
	uint32_t slot_number;
	uint32_t position;
	uint64_t size;

	/* Only a function before frame layout has slot operands; the places are for the ones it has. */
	if (cg_slot_count(func) > MACHINE_SLOT_LIMIT) {
		machine_fail(machine, "too many slots");
		return;
	}

	position = 0;
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		size = cg_slot_at(func, slot_number)->size;
		machine->slot_address[machine->depth][slot_number] = MACHINE_SLOTS + MACHINE_SLOT_AREA * machine->depth + position;
		position += (uint32_t)((size + 15U) & ~(uint64_t)15U);
		if (position > MACHINE_SLOT_AREA) {
			machine_fail(machine, "slots larger than the area of the machine");
			return;
		}
	}
}

/*
 * Runs one function from its entry block until it returns, with its arguments at args_base.
 *
 * A function with a frame is entered as the call leaves it: the return
 * address is pushed and the registers are the caller's.  One before frame
 * layout has no prologue to set the frame pointer, so the machine does it,
 * and it has no slots in the frame, so the machine puts them in memory.  On
 * the return the registers the convention preserves, the stack pointer and,
 * with a frame, the return address are checked.
 */
static void
machine_invoke(
	struct machine *machine,
	const struct cg_func *func,
	uint32_t args_base)
{
	uint32_t saved_vregs[MACHINE_REGISTERS - CG_VREG_BASE];
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t next_block;
	uint32_t entry_ebx;
	uint32_t entry_esi;
	uint32_t entry_edi;
	uint32_t entry_ebp;
	uint32_t entry_esp;
	uint32_t expected_esp;
	uint32_t count;
	uint32_t index;
	unsigned number;
	int jumped;
	int going;

	/* The virtual registers of the caller are not the callee's; the registers named in a lowered function are its own. */
	for (number = 0;
	     number < MACHINE_REGISTERS - CG_VREG_BASE;
	     number++)
		saved_vregs[number] = machine->reg[CG_VREG_BASE + number];

	machine->depth++;
	if (machine->depth >= MACHINE_DEPTH) {
		machine_fail(machine, "calls nested too deep");
		machine->depth--;
		return;
	}

	entry_ebx = machine->reg[I386_EBX];
	entry_esi = machine->reg[I386_ESI];
	entry_edi = machine->reg[I386_EDI];
	entry_ebp = machine->reg[I386_EBP];

	/* The call pushes the return address when the function has a frame; one without a frame gets a stack pointer of its own that is a multiple of 16. */
	if (machine->framed) {
		machine->reg[I386_ESP] = args_base - 4;
		machine_store(machine, args_base - 4, 4, (uint32_t)MACHINE_RETURN);
		entry_esp = args_base - 4;
		expected_esp = entry_esp;
	} else {
		machine->reg[I386_EBP] = args_base - 8;
		machine->reg[I386_ESP] = (args_base - MACHINE_GAP) & ~15U;
		machine_place_slots(machine, func);
		entry_esp = machine->reg[I386_ESP];
		expected_esp = entry_esp;
	}

	/* Follows the jumps from the entry block until a return. */
	block_number = 0;
	going = 1;
	while (going && !machine->failed && machine->steps < MACHINE_STEPS) {
		block = cg_block_at(func, block_number);
		jumped = 0;
		next_block = 0;
		for (inst_number = 0;
		     inst_number < cg_inst_count(block) && going && !jumped && !machine->failed;
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			machine->steps++;

			/* A jump through a table takes the entry the index selects among the entries that follow it. */
			if (inst->opcode == I386_JMP_TABLE) {
				index = machine_read(machine, &inst->op[0]);
				count = 0;
				while (inst_number + 1 + count < cg_inst_count(block) && cg_inst_at(block, inst_number + 1 + count)->opcode == I386_JT_TARGET)
					count++;

				if (index >= count) {
					machine_fail(machine, "jump through a table past its last entry");
				} else {
					next_block = cg_inst_at(block, inst_number + 1 + index)->op[0].u.block;
					jumped = 1;
				}

				continue;
			}

			going = machine_step(machine, inst, &next_block, &jumped);
		}

		if (jumped)
			block_number = next_block;
		else if (going)
			machine_fail(machine, "fell off the end of a block");
	}

	if (machine->steps >= MACHINE_STEPS)
		machine_fail(machine, "step limit");

	if (machine->failed) {
		machine->depth--;
		return;
	}

	/* The return gives back what the convention says: the stack as the call left it, the registers the caller expects to keep. */
	if (machine->reg[I386_ESP] != expected_esp)
		machine_fail(machine, "stack pointer is not where the entry left it at the return");

	if (machine->framed && machine_load(machine, args_base - 4, 4) != (uint32_t)MACHINE_RETURN)
		machine_fail(machine, "return address changed");

	/* A function before frame layout that sets up the table's pointer leaves ebx as it made it: the save and the restore are part of the frame. */
	if (machine->reg[I386_EBX] != entry_ebx && (machine->framed || !machine->pic))
		machine_fail(machine, "ebx not preserved");

	if (!machine->framed && machine->pic)
		machine->reg[I386_EBX] = entry_ebx;

	if (machine->reg[I386_ESI] != entry_esi)
		machine_fail(machine, "esi not preserved");

	if (machine->reg[I386_EDI] != entry_edi)
		machine_fail(machine, "edi not preserved");

	if (machine->framed && machine->reg[I386_EBP] != entry_ebp)
		machine_fail(machine, "ebp not preserved");

	/* The caller gets its frame pointer and its stack pointer back, as they are after the return. */
	machine->reg[I386_EBP] = entry_ebp;
	machine->reg[I386_ESP] = args_base + machine->ret_pop;
	for (number = 0;
	     number < MACHINE_REGISTERS - CG_VREG_BASE;
	     number++)
		machine->reg[CG_VREG_BASE + number] = saved_vregs[number];

	machine->depth--;
}

/* Starts a machine: the memory and registers are zero, or, with a seed, unrelated to each other so that nothing can lean on a value nobody wrote. */
static void
machine_boot(
	struct machine *machine,
	const struct program *program,
	int framed,
	uint64_t seed)
{
	unsigned number;

	/* Everything starts at zero. */
	memset(machine, 0, sizeof(*machine));
	machine->program = program;
	machine->framed = framed;
	machine->state = seed | 1U;
	machine->pic = program != NULL && program->fx.module.pic;

	/* The thread pointer's word holds its own address, and the word the linker keeps for each thread-local symbol holds the symbol's offset from it. */
	machine_store(machine, MACHINE_TP, 4, MACHINE_TP);
	for (number = 0;
	     number < MACHINE_TLS_LIMIT;
	     number++)
		machine_store(machine, MACHINE_TLS_GOT + 4U * number, 4, 0U - MACHINE_TLS_STEP * (number + 1U));

	/* The pair of words of each symbol (the module's number, 1 for the executable, and the offset in its block) the general-dynamic call reads. */
	for (number = 0;
	     number < MACHINE_TLS_LIMIT;
	     number++) {
		machine_store(machine, MACHINE_TLS_PAIRS + 8U * number, 4, 1);
		machine_store(machine, MACHINE_TLS_PAIRS + 8U * number + 4U, 4, 0U - MACHINE_TLS_STEP * (number + 1U));
	}

	/* The slot of each symbol of the table holds the symbol's address. */
	if (machine->pic) {
		for (number = 0;
		     number < MACHINE_SYMBOL_LIMIT;
		     number++)
			machine_store(machine, MACHINE_GOT + 4U * number, 4, MACHINE_SYMBOLS + MACHINE_SYMBOL_SIZE * number);
	}

	/* A seed makes the registers, the flags and the stack below the arguments unrelated values. */
	if (seed == 0)
		return;

	for (number = 0;
	     number < MACHINE_REGISTERS;
	     number++)
		machine->reg[number] = machine_random(machine);

	/* The code under test is entered with ebx not holding the table's start, so a function that calls through the PLT without setting it up is caught. */
	if (machine->pic && machine->reg[I386_EBX] == MACHINE_GOT)
		machine->reg[I386_EBX] ^= 1U;

	machine->carry = machine_random(machine) & 1U;
	machine->zero = machine_random(machine) & 1U;
	machine->sign = machine_random(machine) & 1U;
	machine->overflow = machine_random(machine) & 1U;
	for (number = MACHINE_STACK_LOW;
	     number < MACHINE_ARGS;
	     number++)
		machine->memory[number] = (unsigned char)machine_random(machine);
}

/* Runs a function of a booted machine on the argument words as the outermost function and returns edx:eax, or sets the failure. */
static uint64_t
machine_run_function(
	struct machine *machine,
	const struct cg_func *func,
	const uint32_t *words,
	unsigned word_count)
{
	unsigned number;

	/* The arguments are above the return address, the first at the lowest address. */
	for (number = 0;
	     number < word_count;
	     number++)
		machine_store(machine, MACHINE_ARGS + machine->skew + 4 * number, 4, words[number]);

	machine_invoke(machine, func, MACHINE_ARGS + machine->skew);

	/* Succeeded: the result registers. */
	return ((uint64_t)machine->reg[I386_EDX] << 32) | machine->reg[I386_EAX];
}

/* Runs a function that calls nothing, with the registers zero, and returns edx:eax, or sets the failure. */
static uint64_t
machine_run(
	struct machine *machine,
	const struct cg_func *func,
	const uint32_t *words,
	unsigned word_count)
{
	/* No program: the function is the only one the machine knows. */
	machine_boot(machine, NULL, 0, 0);
	return machine_run_function(machine, func, words, word_count);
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
 * The programs of the next tests: a function written as IR text, with the functions it calls, run on the machine above on many inputs, in
 * the form the lowering makes it and in the forms allocation and frame layout make of it, and compared with what C computes.
 */

/* An argument width at or above this stands for an aggregate passed by value, as many bytes as the width less this. */
#define JOB_AGGREGATE		0x100U

/* The most arguments of a function of a program, and the most words they take. */
#define JOB_ARGS		12U
#define JOB_WORDS		64U

/* The forms a program is run in: as lowered, as allocated with its frame, and as allocated with its frame after the allocator took the hints of the optimizer. */
#define JOB_FORMS		3U

/* How many programs the tests of this part have made and how many runs of them, in each form. */
static unsigned long job_count;
static unsigned long job_runs;
static unsigned long job_form_runs[JOB_FORMS];

/* The functions the tests build and what C computes for each. */
enum job_kind {
	JK_STORE_LOAD, JK_WIDE_LOAD, JK_WORDS_WIDE, JK_SUBWORD, JK_PARTIAL,
	JK_LOCALS, JK_ARRAY, JK_GLOBAL, JK_MEMCPY, JK_MEMSET,
	JK_CALL_SUM3, JK_CALL_WIDE, JK_CALL_BYTE_SIGNED, JK_CALL_BYTE_UNSIGNED, JK_CALL_HALF_SIGNED, JK_CALL_RETURN_SIGNED,
	JK_CALL_MIX, JK_CALL_MANY, JK_CALL_CHAIN, JK_CALL_INDIRECT, JK_CALL_LEAF, JK_CALL_HEAVY, JK_CALL_FACTORIAL,
	JK_AGG_RETURN, JK_AGG_CALLER_MIR, JK_AGG_CALLER_HOST, JK_AGG_ARGUMENT, JK_AGG_PARAMETER, JK_AGG_FORWARD_PARAMETER, JK_AGG_FORWARD_RETURN,
	JK_HEAVY10, JK_HEAVY64, JK_HEAVY_CALL, JK_ALIGNED,
	JK_CX_RETURN, JK_CX_CALL_HOST, JK_CX_FORWARD_HOST, JK_CX_CALL_MIR,
	JK_VA_CALL, JK_VA_WIDE, JK_VA_SUM, JK_VA_I64, JK_VA_BLOCK,
	JK_FP_PASS64, JK_FP_PASS32, JK_FP_DSUM, JK_FP_DMIX, JK_FP_FHALF, JK_FP_DROP, JK_FP_TWICE,
	JK_SFP_PASS64, JK_SFP_DSUM, JK_SFP_FHALF,
	JK_TLS_ADDRESS, JK_TLS_STORE_LOAD, JK_TLS_DIFFERENCE, JK_TLS_CALL, JK_TLS_LIVE,
	JK_ATOMIC_LOAD, JK_ATOMIC_STORE, JK_ATOMIC_RMW, JK_ATOMIC_CAS, JK_ATOMIC_MUL, JK_ATOMIC_FENCE, JK_ATOMIC_SPILL,
	JK_ATOMIC8_LOAD, JK_ATOMIC8_STORE, JK_ATOMIC8_RMW, JK_ATOMIC8_CAS
};

/* The parameters of one function a test builds: its kind and the widths, offsets and sizes its text was made with. */
struct job_case {
	enum job_kind kind;
	unsigned bits;
	unsigned offset;
	unsigned size;
	unsigned count;
	int has_constant;			/* the atomic operation's operand is a constant of the text, not an argument */
	uint32_t constant;
};

/*
 * One program the tests run: the text of its module, the function f under test and the other functions of the module
 * the machine runs, the types of the arguments of f and of its result, and what C computes for it.
 */
struct job {
	const char *name;
	const char *text;
	const char *const *lines;		/* the text as lines, when it is longer than a string constant may be */
	int soft;				/* software floating point */
	const char *callees[3];			/* the other functions of the module that are run, NULL-terminated */
	unsigned argument_count;
	unsigned argument_bits[JOB_ARGS];	/* 8, 16, 32, 64, or JOB_AGGREGATE plus a size */
	unsigned result_bits;			/* 0: no result is compared */
	int result_fp;				/* the result is on the x87 stack */
	int hidden;				/* the result is an aggregate the caller gives the address of in a hidden first argument */
	const enum ir_ext *extensions;
	unsigned extension_count;
	enum ir_ext result_extension;
	int spills;				/* the function under test has more values live than registers, so the allocated forms hold spill slots */
	int misalign;				/* a framed form is entered with a stack pointer that is only a multiple of 4 */
	int uses_pointer;			/* 1: the first argument is the address of the data of the machine; 2: the second is too */
	unsigned runs;				/* how many inputs to run, instead of the samples' pairs */
	int edges;				/* a quarter of the arguments after the pointers are values from the samples, which hold the edges */
	const uint64_t *values0;		/* the values of the first argument to run, instead of the samples */
	unsigned value_count0;
	int (*reference)(const void *context, const uint64_t *arguments, uint64_t *result);
	int (*check_memory)(const void *context, const struct machine *machine, const uint64_t *arguments);
	void (*prepare)(const void *context, struct machine *machine, const uint64_t *arguments);
	const void *context;
};

/* Whether the programs are made as position-independent code, and how many runs of such programs there were. */
static int job_pic;
static unsigned long job_pic_runs;

/* The machine and the program every run uses; they are large, so they are not on the stack. */
static struct machine job_machine;
static struct program job_program;

/* Tells whether a 64-bit pattern is a NaN double: the x87 would turn a signaling one into a quiet one, which no test wants to depend on. */
static int
job_nan64(
	uint64_t bits)
{
	/* The exponent is all ones and the fraction is not zero. */
	return ((bits >> 52) & 0x7ffU) == 0x7ffU && (bits & (((uint64_t)0xfffffUL << 32) | 0xffffffffUL)) != 0;
}

/* Tells whether a 32-bit pattern is a NaN float. */
static int
job_nan32(
	uint32_t bits)
{
	/* The exponent is all ones and the fraction is not zero. */
	return (bits & 0x7f800000UL) == 0x7f800000UL && (bits & 0x7fffffUL) != 0;
}

/* Returns the word k of the aggregate a seed stands for. */
static uint32_t
job_aggregate_word(
	uint64_t seed,
	unsigned k)
{
	uint32_t value;
	unsigned number;

	/* Four bytes, the lowest address least significant. */
	value = 0;
	for (number = 0;
	     number < 4;
	     number++)
		value |= (uint32_t)machine_aggregate_byte(seed, 4 * k + number) << (8 * number);

	return value;
}

/* The function of ten words the program kinds that run out of registers compute. */
static uint32_t
job_heavy10(
	const uint32_t *a)
{
	uint32_t p1;
	uint32_t p2;
	uint32_t p3;
	uint32_t p4;
	uint32_t p5;

	/* Five products, each used again with the words that made them, so that all ten words and all five products are live at once. */
	p1 = a[0] * a[1];
	p2 = a[2] * a[3];
	p3 = a[4] * a[5];
	p4 = a[6] * a[7];
	p5 = a[8] * a[9];
	return ((p1 + a[9]) ^ (p2 + a[8])) + ((p3 ^ a[7]) - (p4 + a[6])) + (p5 ^ a[5]) + a[0] + a[1] + a[2] + a[3] + a[4];
}

/* The function of eight words a called function computes with many values live. */
static uint32_t
job_heavy8(
	const uint32_t *a)
{
	uint32_t p1;
	uint32_t p2;
	uint32_t p3;
	uint32_t p4;

	/* Four products, each used again with the words that made them. */
	p1 = a[0] * a[1];
	p2 = a[2] * a[3];
	p3 = a[4] * a[5];
	p4 = a[6] * a[7];
	return ((p1 + a[7]) ^ (p2 + a[6])) + ((p3 ^ a[5]) - (p4 + a[4])) + a[0] + a[1] + a[2] + a[3];
}

/* Returns the sum the host function sum3 computes. */
static uint32_t
job_sum3(
	uint32_t a,
	uint32_t b,
	uint32_t c)
{
	/* The weights are the position. */
	return a + 2 * b + 3 * c;
}

/* The size of the windows of memory the atomic programs work in and compare: the data of the first pointer and of the second. */
#define ATOMIC_WINDOW		32U

/* Where the expected object of a compare-and-exchange is, from the second pointer. */
#define ATOMIC_EXPECTED_AT	3U

/* The operations of an atomic read-modify-write as the job's count holds them. */
enum atomic_op {
	AO_XCHG, AO_ADD, AO_SUB, AO_AND, AO_OR, AO_XOR
};

/* What an atomic program does, as C computes it: the memory before and after, and the result. */
struct atomic_model {
	unsigned char before_first[ATOMIC_WINDOW];
	unsigned char before_second[ATOMIC_WINDOW];
	unsigned char after_first[ATOMIC_WINDOW];
	unsigned char after_second[ATOMIC_WINDOW];
	uint64_t result;
};

/* Puts a value of size bytes into a window, the least significant byte first. */
static void
atomic_put(
	unsigned char *window,
	unsigned offset,
	unsigned size,
	uint64_t value)
{
	unsigned number;

	/* Little endian. */
	for (number = 0;
	     number < size;
	     number++)
		window[offset + number] = (unsigned char)(value >> (8 * number));
}

/* Returns the index of the argument that holds the value the atomic object starts with; the argument after it seeds the bytes around the objects. */
static unsigned
atomic_initial_index(
	const struct job_case *job)
{
	/* The program that keeps ten words live takes ten arguments, so its extra ones come after them. */
	if (job->kind == JK_ATOMIC_SPILL)
		return 10;

	return 4;
}

/* Applies a read-modify-write to the old value of a width. */
static uint32_t
atomic_apply(
	unsigned op,
	uint32_t old,
	uint32_t operand,
	uint64_t mask)
{
	uint32_t updated;

	/* The new value is made in the width. */
	switch ((enum atomic_op)op) {
	case AO_XCHG:
		updated = operand;
		break;

	case AO_ADD:
		updated = old + operand;
		break;

	case AO_SUB:
		updated = old - operand;
		break;

	case AO_AND:
		updated = old & operand;
		break;

	case AO_OR:
		updated = old | operand;
		break;

	default:
		updated = old ^ operand;
		break;
	}

	return (uint32_t)(updated & mask);
}

/* Where the 8-byte objects of the 8-byte atomic programs are in their windows: both the object and the expected one. */
#define ATOMIC8_AT		8U

/* Applies a read-modify-write to the old 64-bit value. */
static uint64_t
atomic8_apply(
	unsigned op,
	uint64_t old,
	uint64_t operand)
{
	uint64_t updated;

	/* The new value is made in 64 bits. */
	switch ((enum atomic_op)op) {
	case AO_XCHG:
		updated = operand;
		break;

	case AO_ADD:
		updated = old + operand;
		break;

	case AO_SUB:
		updated = old - operand;
		break;

	case AO_AND:
		updated = old & operand;
		break;

	case AO_OR:
		updated = old | operand;
		break;

	default:
		updated = old ^ operand;
		break;
	}

	return updated;
}

/*
 * Computes what an 8-byte atomic program does on its arguments, as C does.
 *
 * The arguments are two pointers, the operand or the desired value, the expected value, the value the object starts with and a
 * seed for the bytes around the objects.  The seed also picks, for some runs, a starting value that carries from the low word to
 * the high one when 1 is added to it, or borrows when 1 is taken from it.
 */
static void
atomic8_model(
	const struct job_case *job,
	const uint64_t *arguments,
	struct atomic_model *model)
{
	uint64_t seed;
	uint64_t initial;
	uint64_t operand;
	uint64_t expected;
	uint64_t updated;
	unsigned number;

	initial = arguments[4];
	seed = arguments[5];

	/* The bytes around the objects. */
	for (number = 0;
	     number < ATOMIC_WINDOW;
	     number++) {
		model->before_first[number] = machine_aggregate_byte(seed, number);
		model->before_second[number] = machine_aggregate_byte(seed ^ 0x5a5a5a5aUL, number);
	}

	/* One run in four starts at a value where the words meet: the low word full, the high one empty, and the other way. */
	switch ((seed >> 8) & 7U) {
	case 0:
		initial = 0xffffffffUL;
		break;

	case 1:
		initial = (uint64_t)1 << 32;
		break;

	default:
		break;
	}

	/* The object starts with its value; the operand is an argument or the constant of the text. */
	atomic_put(model->before_first, ATOMIC8_AT, 8, initial);
	operand = arguments[2];
	if (job->has_constant)
		operand = job->constant;

	memcpy(model->after_first, model->before_first, ATOMIC_WINDOW);
	memcpy(model->after_second, model->before_second, ATOMIC_WINDOW);
	model->result = 0;

	switch (job->kind) {
	case JK_ATOMIC8_LOAD:
		model->result = initial;
		break;

	case JK_ATOMIC8_STORE:
		/* The store changes the object, and the program reads it back. */
		atomic_put(model->after_first, ATOMIC8_AT, 8, operand);
		model->result = operand;
		break;

	case JK_ATOMIC8_RMW:
		/* The program returns the old value, the value after, or the old value plus the operand plus one (a value made before the access and used after it). */
		updated = atomic8_apply(job->count, initial, operand);
		atomic_put(model->after_first, ATOMIC8_AT, 8, updated);
		model->result = initial;
		if (job->size == 1)
			model->result = updated;
		else if (job->size == 2)
			model->result = initial + operand + 1;
		break;

	default:
		/* The expected object holds the initial value half of the time and an argument the other half. */
		expected = arguments[3];
		if ((seed & 1U) != 0)
			expected = initial;

		atomic_put(model->before_second, ATOMIC8_AT, 8, expected);
		memcpy(model->after_second, model->before_second, ATOMIC_WINDOW);
		if (expected == initial) {
			atomic_put(model->after_first, ATOMIC8_AT, 8, operand);
			model->result = 1;
		} else {
			atomic_put(model->after_second, ATOMIC8_AT, 8, initial);
		}
		break;
	}
}

/*
 * Computes what an atomic program does on its arguments, as C does.
 *
 * The data of the machine around the atomic object is made of bytes the arguments seed, so that a store of the wrong width or at
 * the wrong place shows in the bytes beside the object.  The first argument that is not a pointer is the operand or the desired
 * value; the argument at the initial index is what the object starts with.
 */
static void
atomic_model(
	const struct job_case *job,
	const uint64_t *arguments,
	struct atomic_model *model)
{
	uint64_t mask;
	uint64_t seed;
	uint32_t initial;
	uint32_t operand;
	uint32_t updated;
	uint32_t expected;
	uint32_t words[7];
	unsigned bytes;
	unsigned index;
	unsigned number;

	/* The programs of 8 bytes have a model of their own. */
	if (job->kind >= JK_ATOMIC8_LOAD) {
		atomic8_model(job, arguments, model);
		return;
	}

	bytes = job->bits / 8;
	mask = sim_mask(job->bits);
	index = atomic_initial_index(job);
	initial = (uint32_t)(arguments[index] & mask);
	seed = arguments[index + 1];

	/* The bytes around the objects. */
	for (number = 0;
	     number < ATOMIC_WINDOW;
	     number++) {
		model->before_first[number] = machine_aggregate_byte(seed, number);
		model->before_second[number] = machine_aggregate_byte(seed ^ 0x5a5a5a5aUL, number);
	}

	/* The object starts with its value; the operand is an argument or the constant of the text. */
	atomic_put(model->before_first, job->offset, bytes, initial);
	operand = (uint32_t)(arguments[2] & mask);
	if (job->has_constant)
		operand = job->constant & (uint32_t)mask;

	memcpy(model->after_first, model->before_first, ATOMIC_WINDOW);
	memcpy(model->after_second, model->before_second, ATOMIC_WINDOW);
	model->result = 0;

	switch (job->kind) {
	case JK_ATOMIC_LOAD:
		model->result = initial;
		break;

	case JK_ATOMIC_STORE:
		/* The store changes the object, and the program reads it back. */
		atomic_put(model->after_first, job->offset, bytes, operand);
		model->result = operand;
		break;

	case JK_ATOMIC_RMW:
		/* The program returns the old value, or when it ignores that, the value after. */
		updated = atomic_apply(job->count, initial, operand, mask);
		atomic_put(model->after_first, job->offset, bytes, updated);
		model->result = initial;
		if (job->size != 0)
			model->result = updated;
		break;

	case JK_ATOMIC_CAS:
		/* The expected object holds the initial value half of the time and an argument the other half; the desired value is the argument 2. */
		expected = (uint32_t)(arguments[3] & mask);
		if ((seed & 1U) != 0)
			expected = initial;

		atomic_put(model->before_second, ATOMIC_EXPECTED_AT, bytes, expected);
		memcpy(model->after_second, model->before_second, ATOMIC_WINDOW);
		if (expected == initial) {
			atomic_put(model->after_first, job->offset, bytes, operand);
			model->result = 1;
		} else {
			atomic_put(model->after_second, ATOMIC_EXPECTED_AT, bytes, initial);
		}
		break;

	case JK_ATOMIC_MUL:
		/* The loop stores the old value in the expected object, and the exchange then succeeds. */
		updated = (uint32_t)(((uint64_t)initial * (uint64_t)operand) & mask);
		atomic_put(model->after_first, job->offset, bytes, updated);
		atomic_put(model->after_second, ATOMIC_EXPECTED_AT, bytes, initial);
		model->result = updated;
		break;

	case JK_ATOMIC_FENCE:
		operand = (uint32_t)arguments[2];
		atomic_put(model->after_first, job->offset, 4, operand);
		model->result = operand;
		break;

	default:
		/* The program that keeps ten words live: an and, an add and a compare-and-exchange of a byte, then the sum of the words. */
		for (number = 0;
		     number < 7;
		     number++)
			words[number] = (uint32_t)arguments[3 + number];

		updated = atomic_apply(AO_AND, initial, operand, mask);
		expected = atomic_apply(AO_ADD, updated, operand, mask);
		if ((seed & 1U) != 0)
			atomic_put(model->before_second, ATOMIC_EXPECTED_AT, 1, expected);

		atomic_put(model->after_first, job->offset, 1, expected);
		memcpy(model->after_second, model->before_second, ATOMIC_WINDOW);
		model->result = (uint32_t)(words[0] * words[1] + words[2] * words[3] + words[4] * words[5] + (words[6] ^ words[0]) + initial + updated);
		if (model->before_second[ATOMIC_EXPECTED_AT] == expected) {
			atomic_put(model->after_first, job->offset, 1, operand);
			model->result = (uint32_t)(model->result + 1);
		} else {
			atomic_put(model->after_second, ATOMIC_EXPECTED_AT, 1, expected);
		}

		for (number = 0;
		     number < 7;
		     number++)
			model->result = (uint32_t)(model->result + words[number]);
		break;
	}
}

/* Computes what a program returns, as C does: 1 with the result, or 0 for an input the program has no defined value on. */
static int
job_reference(
	const void *context,
	const uint64_t *arguments,
	uint64_t *result)
{
	const struct job_case *job;
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t words[10];
	uint32_t x;
	uint32_t y;
	uint32_t z;
	uint32_t array[8];
	uint32_t hash;
	uint32_t count;
	uint64_t wide;
	struct atomic_model model;
	unsigned number;
	int number_signed;

	job = context;
	a = (uint32_t)arguments[0];
	b = (uint32_t)arguments[1];
	c = (uint32_t)arguments[2];
	d = (uint32_t)arguments[3];

	/* What the function computes, by kind. */
	switch (job->kind) {
	case JK_STORE_LOAD:
		*result = arguments[1] & sim_mask(job->bits);
		break;

	case JK_WIDE_LOAD:
		if (job->offset == 12)
			*result = arguments[1] >> 32;
		else
			*result = arguments[1] & 0xffffffffU;
		break;

	case JK_WORDS_WIDE:
		*result = ((uint64_t)c << 32) | b;
		break;

	case JK_SUBWORD:
		*result = (uint32_t)(((b >> 8) & 0xffU) + ((uint32_t)(int32_t)(int16_t)(uint16_t)(b >> 16) << 8));
		break;

	case JK_PARTIAL:
		*result = (b & 0xffU) | ((c & 0xffU) << 8) | ((d & 0xffffU) << 16);
		break;

	case JK_LOCALS:
		*result = (uint32_t)(a - b);
		break;

	case JK_ARRAY:
		/* The array holds a + i * b; the hash reads it from the last to the first. */
		for (number = 0;
		     number < 8;
		     number++)
			array[number] = a + (uint32_t)number * b;

		hash = 0;
		for (number_signed = 7;
		     number_signed >= 0;
		     number_signed--)
			hash = hash * 3 + array[number_signed];

		*result = hash;
		break;

	case JK_GLOBAL:
		*result = (uint32_t)(a + 3 * b);
		break;

	case JK_TLS_ADDRESS:
		/* The thread pointer, less the symbol's distance from it, plus the offset into the object. */
		*result = (uint32_t)(MACHINE_TP - MACHINE_TLS_STEP * job->size + job->offset);
		break;

	case JK_TLS_STORE_LOAD:
		*result = a;
		break;

	case JK_TLS_DIFFERENCE:
		/* The two symbols are the size-th and the count-th of the module's thread-local ones, so the addresses differ by the distance between them. */
		*result = (uint32_t)((MACHINE_TP - MACHINE_TLS_STEP * job->size) - (MACHINE_TP - MACHINE_TLS_STEP * job->count));
		break;

	case JK_TLS_CALL:
		*result = (uint32_t)(a + 1);
		break;

	case JK_TLS_LIVE:
		/* The sum a + b, plus the stored a + b + a read back. */
		*result = (uint32_t)((a + b + a) + (a + b));
		break;

	case JK_MEMCPY:
	case JK_MEMSET:
		*result = 0;
		break;

	case JK_ATOMIC_LOAD:
	case JK_ATOMIC_STORE:
	case JK_ATOMIC_RMW:
	case JK_ATOMIC_CAS:
	case JK_ATOMIC_MUL:
	case JK_ATOMIC_FENCE:
	case JK_ATOMIC_SPILL:
	case JK_ATOMIC8_LOAD:
	case JK_ATOMIC8_STORE:
	case JK_ATOMIC8_RMW:
	case JK_ATOMIC8_CAS:
		atomic_model(job, arguments, &model);
		*result = model.result;
		break;

	case JK_CALL_SUM3:
		*result = (uint32_t)(job_sum3(a, b, c) + a);
		break;

	case JK_CALL_WIDE:
		*result = arguments[0] + 5 * (uint64_t)b + arguments[0];
		break;

	case JK_CALL_BYTE_SIGNED:
		*result = (uint32_t)((uint32_t)(int32_t)(int8_t)a + 1);
		break;

	case JK_CALL_BYTE_UNSIGNED:
		*result = (a & 0xffU) + 1;
		break;

	case JK_CALL_HALF_SIGNED:
		*result = (uint32_t)((uint32_t)(int32_t)(int16_t)a + 1);
		break;

	case JK_CALL_RETURN_SIGNED:
		*result = (uint32_t)(int32_t)(int8_t)(a + 1);
		break;

	case JK_CALL_MIX:
		*result = 3 * (uint64_t)a + arguments[1] + 5 * (uint64_t)(uint32_t)(int32_t)(int8_t)(uint8_t)arguments[2];
		break;

	case JK_CALL_MANY:
		for (number = 0;
		     number < 10;
		     number++)
			words[number] = (uint32_t)arguments[number];

		x = 0;
		for (number = 0;
		     number < 10;
		     number++)
			x += (uint32_t)(number + 1) * words[number];

		*result = (uint32_t)(x + a);
		break;

	case JK_CALL_CHAIN:
		x = job_sum3(a, b, c);
		y = x + 1;
		z = job_sum3(y, a, x);
		*result = (uint32_t)(z + b);
		break;

	case JK_CALL_INDIRECT:
		*result = (uint32_t)((a + 1) * (b + 1) + a);
		break;

	case JK_CALL_LEAF:
		/* leaf(p, q) = 3p + (q ^ p) */
		x = 3 * a + (b ^ a);
		y = 3 * x + (c ^ x);
		*result = (uint32_t)(y + a);
		break;

	case JK_CALL_HEAVY:
		words[0] = a;
		words[1] = b;
		words[2] = c;
		words[3] = a ^ b;
		words[4] = b ^ c;
		words[5] = c ^ a;
		words[6] = a + b;
		words[7] = b + c;
		*result = (uint32_t)(job_heavy8(words) + a);
		break;

	case JK_CALL_FACTORIAL:
		x = a & 3U;
		hash = 1;
		for (count = 2;
		     count <= x;
		     count++)
			hash *= count;

		*result = hash;
		break;

	case JK_AGG_RETURN:
	case JK_AGG_FORWARD_RETURN:
		*result = 0;
		break;

	case JK_AGG_CALLER_MIR:
		/* mk(p) makes { p, 2p, 3p }; the caller weighs the fields 1, 10 and 100. */
		*result = (uint32_t)(321 * a + 321 * b);
		break;

	case JK_AGG_CALLER_HOST:
		if (job->size == 12)
			*result = (uint32_t)(a + 10 * (2 * a) + 100 * (3 * a) + b);
		else
			*result = (uint32_t)(a + 10 * (5 * a) + 100 * (10 * a) + b);
		break;

	case JK_AGG_ARGUMENT:
		if (job->size == 12) {
			*result = (uint32_t)(a + 2 * b + 3 * c + 4 * d);
		} else if (job->size == 5) {
			/* The five bytes are the four of a and the low one of b; then comes c. */
			x = 0;
			for (number = 0;
			     number < 4;
			     number++)
				x += (uint32_t)(number + 1) * ((a >> (8 * number)) & 0xffU);

			*result = (uint32_t)(x + 5 * (b & 0xffU) + 100 * c);
		} else {
			/* The words are a + i * b; then comes c. */
			x = 0;
			for (number = 0;
			     number < 10;
			     number++)
				x += (uint32_t)(number + 1) * (a + (uint32_t)number * b);

			*result = (uint32_t)(x + 1000 * c);
		}
		break;

	case JK_AGG_PARAMETER:
		if (job->size == 12) {
			*result = (uint32_t)(job_aggregate_word(arguments[0], 0) + 3 * job_aggregate_word(arguments[0], 1) + 5 * job_aggregate_word(arguments[0], 2) + b);
		} else if (job->size == 5) {
			*result = (uint32_t)(job_aggregate_word(arguments[0], 0) + 7 * (uint32_t)machine_aggregate_byte(arguments[0], 4) + b);
		} else {
			*result = (uint32_t)(job_aggregate_word(arguments[0], 0) + 3 * job_aggregate_word(arguments[0], 5) + 5 * job_aggregate_word(arguments[0], 9) + b);
		}
		break;

	case JK_AGG_FORWARD_PARAMETER:
		*result = (uint32_t)(job_aggregate_word(arguments[0], 0) + 2 * job_aggregate_word(arguments[0], 1) + 3 * job_aggregate_word(arguments[0], 2) + 4 * b);
		break;

	case JK_HEAVY10:
		for (number = 0;
		     number < 10;
		     number++)
			words[number] = (uint32_t)arguments[number];

		*result = job_heavy10(words);
		break;

	case JK_HEAVY64:
		*result = ((((arguments[0] + arguments[1]) ^ (arguments[2] - arguments[3])) + (arguments[0] & arguments[3])) - (arguments[1] | arguments[2])) ^ arguments[0];
		break;

	case JK_HEAVY_CALL:
		x = job_sum3(a, b, c);
		y = job_sum3(d, (uint32_t)arguments[4], (uint32_t)arguments[5]);
		*result = (uint32_t)(x * y + a + b + c + d + (uint32_t)arguments[4] + (uint32_t)arguments[5] + x);
		break;

	case JK_ALIGNED:
		*result = (uint32_t)(a + 1);
		break;

	case JK_CX_RETURN:
		/* The real part is the first argument and the imaginary part the second, in edx:eax. */
		*result = ((uint64_t)b << 32) | a;
		break;

	case JK_CX_CALL_HOST:
		/* cf(a) is { 3a + 1, 5a + 2 }; the function weighs the parts 1 and 7 and adds b. */
		*result = (uint32_t)((3 * a + 1) + 7 * (5 * a + 2) + b);
		break;

	case JK_CX_FORWARD_HOST:
		*result = ((uint64_t)(uint32_t)(5 * a + 2) << 32) | (uint32_t)(3 * a + 1);
		break;

	case JK_CX_CALL_MIR:
		/* mk(p) is { p, 2p + 1 }; the function weighs the parts 1 and 10. */
		*result = (uint32_t)(a + 10 * (2 * a + 1));
		break;

	case JK_VA_CALL:
		*result = (uint32_t)(a + b + c);
		break;

	case JK_VA_WIDE:
		*result = arguments[0] + arguments[1];
		break;

	case JK_VA_SUM:
		/* The count is masked to the three arguments the caller passes. */
		x = a & 3U;
		hash = 0;
		for (number = 0;
		     number < x;
		     number++)
			hash += (uint32_t)arguments[1 + number];

		*result = hash;
		break;

	case JK_VA_I64:
		/* One or two 64-bit values follow the count. */
		wide = arguments[1];
		if ((a & 1U) != 0)
			wide += arguments[2];

		*result = wide;
		break;

	case JK_VA_BLOCK:
		*result = (uint32_t)(a + job_aggregate_word(arguments[1], 0) + 2 * job_aggregate_word(arguments[1], 1) + 3 * job_aggregate_word(arguments[1], 2) + 5 * c);
		break;

	case JK_FP_PASS64:
	case JK_SFP_PASS64:
		if (job_nan64(arguments[0]))
			return 0;

		*result = arguments[0];
		break;

	case JK_FP_PASS32:
		if (job_nan32(a))
			return 0;

		*result = a;
		break;

	case JK_FP_DSUM:
	case JK_SFP_DSUM:
		if (job_nan64(arguments[0]) || job_nan64(arguments[1]))
			return 0;

		wide = machine_double_bits(machine_double(arguments[0]) + machine_double(arguments[1]));
		if (job_nan64(wide))
			return 0;

		*result = wide;
		break;

	case JK_FP_DMIX:
		if (job_nan32(a) || job_nan64(arguments[2]))
			return 0;

		wide = machine_double_bits(machine_float(a) + (double)(int32_t)b + machine_double(arguments[2]));
		if (job_nan64(wide))
			return 0;

		*result = wide;
		break;

	case JK_FP_FHALF:
	case JK_SFP_FHALF:
		if (job_nan32(a))
			return 0;

		*result = machine_float_bits(machine_float(a) / 2.0);
		break;

	case JK_FP_DROP:
		*result = 42;
		break;

	case JK_FP_TWICE:
		if (job_nan64(arguments[0]))
			return 0;

		wide = machine_double_bits(machine_double(arguments[0]) + machine_double(arguments[0]));
		if (job_nan64(wide))
			return 0;

		*result = wide;
		break;

	default:
		return 0;
	}

	return 1;
}

/* Compares the bytes of the machine's memory at an address with the bytes a test expects: the expected ones, and zero in the rest of the window. */
static int
job_window(
	const struct machine *machine,
	uint32_t address,
	const unsigned char *expected,
	unsigned window)
{
	unsigned number;

	/* Every byte of the window must match. */
	for (number = 0;
	     number < window;
	     number++) {
		if (machine->memory[address + number] != expected[number])
			return 0;
	}

	return 1;
}

/* Puts a value of size bytes into the expected bytes of a window, the least significant byte first. */
static void
job_put(
	unsigned char *expected,
	unsigned offset,
	unsigned size,
	uint64_t value)
{
	unsigned number;

	/* Little endian. */
	for (number = 0;
	     number < size;
	     number++)
		expected[offset + number] = (unsigned char)(value >> (8 * number));
}

/* Checks the memory a program left: the bytes it was to write are where C puts them and nothing around them was touched. */
static int
job_check_memory(
	const void *context,
	const struct machine *machine,
	const uint64_t *arguments)
{
	const struct job_case *job;
	struct atomic_model model;
	unsigned char expected[128];
	uint32_t a;
	uint32_t b;
	uint32_t address;
	unsigned number;
	unsigned window;

	job = context;

	/* An atomic program changes the object and, for a compare-and-exchange, the expected one, and nothing around them. */
	if (job->kind >= JK_ATOMIC_LOAD) {
		atomic_model(job, arguments, &model);
		return job_window(machine, MACHINE_POINTER, model.after_first, ATOMIC_WINDOW) && job_window(machine, MACHINE_POINTER_SECOND, model.after_second, ATOMIC_WINDOW);
	}

	a = (uint32_t)arguments[0];
	b = (uint32_t)arguments[1];
	memset(expected, 0, sizeof(expected));
	address = MACHINE_POINTER;
	window = 64;

	/* The bytes each kind writes. */
	switch (job->kind) {
	case JK_STORE_LOAD:
		job_put(expected, job->offset, job->bits / 8, arguments[1]);
		break;

	case JK_WIDE_LOAD:
		job_put(expected, 8, 8, arguments[1]);
		break;

	case JK_WORDS_WIDE:
		job_put(expected, 8, 4, b);
		job_put(expected, 12, 4, (uint32_t)arguments[2]);
		break;

	case JK_SUBWORD:
		job_put(expected, 4, 4, b);
		break;

	case JK_PARTIAL:
		job_put(expected, 8, 4, (b & 0xffU) | (((uint32_t)arguments[2] & 0xffU) << 8) | (((uint32_t)arguments[3] & 0xffffU) << 16));
		break;

	case JK_MEMCPY:
		/* The destination starts three bytes in and the source one byte in. */
		for (number = 0;
		     number < job->size;
		     number++)
			expected[3 + number] = machine_aggregate_byte(arguments[2], 1 + number);

		window = 64 + 16;
		break;

	case JK_MEMSET:
		for (number = 0;
		     number < job->size;
		     number++)
			expected[1 + number] = (unsigned char)b;

		if (job->bits == 1) {
			for (number = 0;
			     number < job->size;
			     number++)
				expected[1 + number] = 0xa5;
		}

		window = 64 + 16;
		break;

	case JK_AGG_RETURN:
		address = MACHINE_POINTER_SECOND;
		if (job->size == 12) {
			job_put(expected, 0, 4, a);
			job_put(expected, 4, 4, b);
			job_put(expected, 8, 4, a + b);
		} else if (job->size == 5) {
			job_put(expected, 0, 4, a);
			job_put(expected, 4, 1, b);
		} else {
			for (number = 0;
			     number < 10;
			     number++)
				job_put(expected, 4 * number, 4, a + (uint32_t)number * b);
		}
		break;

	case JK_AGG_FORWARD_RETURN:
		address = MACHINE_POINTER_SECOND;
		job_put(expected, 0, 4, a);
		job_put(expected, 4, 4, 2 * a);
		job_put(expected, 8, 4, 3 * a);
		break;

	case JK_TLS_STORE_LOAD:
		/* The word four bytes into the symbol's block holds the value. */
		address = MACHINE_TP - MACHINE_TLS_STEP * job->size;
		job_put(expected, 4, 4, a);
		window = 8;
		break;

	case JK_TLS_CALL:
		address = MACHINE_TP - MACHINE_TLS_STEP * job->size;
		job_put(expected, 4, 4, (uint32_t)(a + 1));
		window = 8;
		break;

	case JK_TLS_LIVE:
		address = MACHINE_TP - MACHINE_TLS_STEP * job->size;
		job_put(expected, 4, 4, (uint32_t)(a + b + a));
		window = 8;
		break;

	default:
		break;
	}

	return job_window(machine, address, expected, window);
}

/* Fills the source of a copy with a pattern, before the program runs. */
static void
job_prepare(
	const void *context,
	struct machine *machine,
	const uint64_t *arguments)
{
	const struct job_case *job;
	struct atomic_model model;
	unsigned number;

	job = context;

	/* An atomic program starts from the bytes the model made, around the objects too. */
	if (job->kind >= JK_ATOMIC_LOAD) {
		atomic_model(job, arguments, &model);
		memcpy(machine->memory + MACHINE_POINTER, model.before_first, ATOMIC_WINDOW);
		memcpy(machine->memory + MACHINE_POINTER_SECOND, model.before_second, ATOMIC_WINDOW);
		return;
	}

	/* Only the copies read memory the machine does not start with. */
	if (job->kind != JK_MEMCPY)
		return;

	for (number = 0;
	     number < 128;
	     number++)
		machine->memory[MACHINE_POINTER_SECOND + number] = machine_aggregate_byte(arguments[2], number);
}

/* Lowers a function of the module of a program, and for the allocated forms allocates it and lays out its frame; returns 1 when it is ready to run. */
static int
program_add(
	struct program *program,
	const char *name,
	unsigned form)
{
	const struct cg_target_ops *ops;
	struct program_func *entry;
	struct ir_func *ir;
	int status;

	/* The code generator of the module's kind of code: position independent code keeps ebx. */
	ops = cg_target_ops_for_module(&program->fx.module);

	/* The function is in the module. */
	ir = fixture_function(&program->fx, name);
	if (ir == NULL)
		return 0;

	if (program->count >= PROGRAM_FUNCS) {
		CHECK(0);
		return 0;
	}

	/* The function is counted as soon as it exists, so that closing the program frees it even when a later step fails. */
	entry = &program->funcs[program->count];
	entry->name = name;
	cg_func_init(&entry->func, &program->fx.arena, name);
	program->count++;
	status = i386_lower_function(&entry->func, &program->fx.module, ir, &program->fx.diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(program->fx.log);
		return 0;
	}

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&entry->func, ops);
	status = cg_verify(&entry->func, ops, 0, &program->fx.diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return 0;

	if (form == 0)
		return 1;

	/* The allocated forms: registers, then the frame, as the code generator does them. */
	status = cg_allocate(&entry->func, ops, form == 2, &program->fx.diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(program->fx.log);
		return 0;
	}

	i386_finish_frame(&entry->func);
	status = cg_verify(&entry->func, ops, 1, &program->fx.diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(program->fx.log);
		return 0;
	}

	return 1;
}

/* Parses the module of a job and makes the machine functions of the function under test and of the functions it calls; returns 1 when the program is ready. */
static int
program_open(
	struct program *program,
	const struct job *job,
	unsigned form)
{
	const char *lines[2];
	unsigned number;

	/* The module as the text says it. */
	memset(program, 0, sizeof(*program));
	lines[0] = job->text;
	lines[1] = NULL;
	if (job->lines != NULL)
		fixture_parse(&program->fx, job->lines, job->soft);
	else
		fixture_parse(&program->fx, lines, job->soft);

	if (!program->fx.parsed)
		return 0;
	program->fx.module.pic = job_pic;

	/* The widening of the arguments and the result, which the front end would have set from the C types. */
	if (job->extensions != NULL)
		set_extensions(&program->fx, "f", job->extensions, job->extension_count, job->result_extension);
	else if (job->result_extension != IR_EXT_NONE)
		set_extensions(&program->fx, "f", NULL, 0, job->result_extension);

	/* The function under test is the first; the ones it calls follow. */
	if (!program_add(program, "f", form))
		return 0;

	for (number = 0;
	     job->callees[number] != NULL && number < 3;
	     number++) {
		if (!program_add(program, job->callees[number], form))
			return 0;
	}

	return 1;
}

/* Frees the machine functions and the module of a program. */
static void
program_close(
	struct program *program)
{
	unsigned number;

	/* The functions first, since their arena belongs to the fixture. */
	for (number = 0;
	     number < program->count;
	     number++)
		cg_func_free(&program->funcs[number].func);

	program->count = 0;
	fixture_close(&program->fx);
}

/* Fills the argument words of one input: a 64-bit value is two words, an aggregate is its bytes, a narrower value is one word whose upper bits are junk. */
static unsigned
job_arguments(
	uint32_t *words,
	unsigned bits,
	uint64_t value,
	uint64_t *state)
{
	unsigned size;
	unsigned count;
	unsigned number;
	unsigned shift;

	/* An aggregate is as many words as its size needs; the bytes of the last word after the aggregate are junk. */
	if (bits >= JOB_AGGREGATE) {
		size = bits - JOB_AGGREGATE;
		count = (size + 3) / 4;
		for (number = 0;
		     number < count;
		     number++)
			words[number] = (uint32_t)sim_random(state);

		for (number = 0;
		     number < size;
		     number++) {
			shift = 8 * (number % 4);
			words[number / 4] = (words[number / 4] & ~((uint32_t)0xffU << shift)) | ((uint32_t)machine_aggregate_byte(value, number) << shift);
		}

		return count;
	}

	return sim_arguments(words, bits, value, state);
}

/* Runs a program once on a set of arguments, in the form it is in, and compares what comes back with the reference. */
static void
job_run_once(
	const struct job *job,
	unsigned form,
	uint64_t *arguments,
	uint64_t *state,
	int *failed)
{
	struct machine *machine;
	uint32_t words[JOB_WORDS];
	uint64_t expected;
	uint64_t actual;
	uint64_t mask;
	unsigned count;
	unsigned number;
	char text_a[20];
	char text_b[20];
	char text_got[20];
	char text_want[20];
	int valid;

	machine = &job_machine;

	/* An argument that is the address of the machine's data. */
	if (job->uses_pointer >= 1)
		arguments[0] = MACHINE_POINTER;

	if (job->uses_pointer >= 2)
		arguments[1] = MACHINE_POINTER_SECOND;

	/* What C computes; an input the program has no defined value on is skipped. */
	expected = 0;
	if (job->reference != NULL) {
		valid = job->reference(job->context, arguments, &expected);
		if (!valid)
			return;
	}

	/* The arguments as the caller leaves them on the stack, behind the hidden pointer of an aggregate result. */
	count = 0;
	if (job->hidden) {
		words[0] = MACHINE_POINTER_SECOND;
		count = 1;
	}

	for (number = 0;
	     number < job->argument_count;
	     number++)
		count += job_arguments(words + count, job->argument_bits[number], arguments[number], state);

	/* Runs the function; the registers start from a seed that changes with every run. */
	machine_boot(machine, &job_program, form > 0, (sim_random(state) >> 16) | 1U);
	if (job->misalign && form > 0)
		machine->skew = 4U * (uint32_t)((sim_random(state) >> 20) & 3U);
	if (job->prepare != NULL)
		job->prepare(job->context, machine, arguments);

	actual = machine_run_function(machine, &job_program.funcs[0].func, words, count);
	job_runs++;
	job_form_runs[form]++;
	if (job_pic)
		job_pic_runs++;
	sim_text(text_a, arguments[0]);
	sim_text(text_b, arguments[1]);
	if (machine->failed) {
		printf("  %s (form %u): the machine failed (%s), inputs %s %s\n", job->name, form, machine->why != NULL ? machine->why : "?", text_a, text_b);
		CHECK(0);
		*failed = 1;
		return;
	}

	/* An aggregate result is returned with the pop of the hidden pointer and the address of the result in eax; nothing else pops. */
	if (machine->ret_pop != (job->hidden ? 4U : 0U)) {
		printf("  %s (form %u): the function popped %lu bytes of arguments, inputs %s %s\n", job->name, form, (unsigned long)machine->ret_pop, text_a, text_b);
		CHECK(0);
		*failed = 1;
		return;
	}

	if (job->hidden && machine->reg[I386_EAX] != MACHINE_POINTER_SECOND) {
		printf("  %s (form %u): eax is not the address of the aggregate result, inputs %s %s\n", job->name, form, text_a, text_b);
		CHECK(0);
		*failed = 1;
		return;
	}

	/* The x87 stack is empty at a return, except for the one value a function that returns a float or a double leaves on it. */
	if (machine->fp_depth != (job->result_fp ? 1U : 0U)) {
		printf("  %s (form %u): the x87 stack holds %u values at the return, inputs %s %s\n", job->name, form, machine->fp_depth, text_a, text_b);
		CHECK(0);
		*failed = 1;
		return;
	}

	/* The result: the x87 stack top, or eax, or edx:eax, cut to the width of the result. */
	if (job->result_bits != 0) {
		mask = sim_mask(job->result_bits);
		if (job->result_fp) {
			if (job->result_bits == 32)
				actual = machine_float_bits(machine->fp[0]);
			else
				actual = machine_double_bits(machine->fp[0]);
		}

		actual &= mask;
		expected &= mask;
		if (actual != expected) {
			printf("  %s (form %u): inputs %s %s: got %s, expected %s\n", job->name, form, text_a, text_b, sim_text(text_got, actual), sim_text(text_want, expected));
			CHECK(actual == expected);
			*failed = 1;
			return;
		}
	}

	/* The memory the function wrote, when the job looks at it. */
	if (job->check_memory != NULL && !job->check_memory(job->context, machine, arguments)) {
		printf("  %s (form %u): the memory is wrong after inputs %s %s\n", job->name, form, text_a, text_b);
		CHECK(0);
		*failed = 1;
	}
}

/* Tells whether the allocation made a frame slot for a spilled register: 1 or 0. */
static int
job_has_spill(
	const struct cg_func *func)
{
	uint32_t slot_number;

	/* A slot the allocator made is marked. */
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		if (cg_slot_at(func, slot_number)->is_spill)
			return 1;
	}

	return 0;
}

/* Runs one job in its three forms on many inputs. */
static void
job_run(
	const struct job *job)
{
	uint64_t state;
	uint64_t arguments[JOB_ARGS];
	unsigned long failures_before;
	unsigned total;
	unsigned limit;
	unsigned input;
	unsigned form;
	unsigned number;
	int failed;

	job_count++;
	failures_before = check_failures;
	total = (unsigned)(sizeof(sample_values) / sizeof(sample_values[0]));
	failed = 0;

	/* As lowered, as allocated with the frame, and as allocated with the optimizer's hints. */
	for (form = 0;
	     form < JOB_FORMS && !failed;
	     form++) {
		if (!program_open(&job_program, job, form)) {
			program_close(&job_program);
			break;
		}

		/* A program that is to run out of registers must have spilled in the forms with registers, or the test does not test spills. */
		if (job->spills && form > 0)
			CHECK(job_has_spill(&job_program.funcs[0].func));

		state = ((uint64_t)0x9e3779b9UL << 32) | (uint64_t)0x7f4a7c15UL;

		/* One or two arguments run every pair of sample values and then some random ones; more run each sample as the first with random others. */
		if (job->runs != 0)
			limit = job->runs;
		else if (job->values0 != NULL)
			limit = job->value_count0;
		else if (job->argument_count <= 2)
			limit = total * total + 64;
		else
			limit = total * 3 + 64;

		for (input = 0;
		     input < limit && check_failures == failures_before;
		     input++) {
			for (number = 0;
			     number < JOB_ARGS;
			     number++)
				arguments[number] = sim_random(&state);

			if (job->runs != 0) {
				/* The arguments are random, and some are values of the samples, which hold the edges of each width. */
				if (job->edges) {
					for (number = 2;
					     number < JOB_ARGS;
					     number++) {
						if (((arguments[number] >> 40) & 3U) == 0)
							arguments[number] = sample_value(&sample_values[(arguments[number] >> 8) % total]);
					}
				}
			} else if (job->values0 != NULL) {
				arguments[0] = job->values0[input];
			} else if (job->argument_count <= 2 && input < total * total) {
				if (job->argument_count < 2 && (input % total) != 0)
					continue;

				arguments[0] = sample_value(&sample_values[input / total]);
				arguments[1] = sample_value(&sample_values[input % total]);
			} else if (job->argument_count > 2 && input < total * 3) {
				arguments[0] = sample_value(&sample_values[input % total]);
				if (input >= total)
					arguments[1] = sample_value(&sample_values[(input + 7) % total]);
			}

			job_run_once(job, form, arguments, &state, &failed);
			if (failed)
				break;
		}

		program_close(&job_program);
	}
}

/* Sets the widths of the arguments of a job from letters: b is 8 bits, h 16, w 32 and q 64. */
static void
job_widths(
	struct job *job,
	const char *letters)
{
	unsigned number;

	/* One letter for each argument. */
	job->argument_count = (unsigned)strlen(letters);
	for (number = 0;
	     number < job->argument_count;
	     number++) {
		switch (letters[number]) {
		case 'b':
			job->argument_bits[number] = 8;
			break;

		case 'h':
			job->argument_bits[number] = 16;
			break;

		case 'q':
			job->argument_bits[number] = 64;
			break;

		default:
			job->argument_bits[number] = 32;
			break;
		}
	}
}

/* Starts the description of a job: its name, text, the kind and the widths of its arguments and result. */
static void
job_start(
	struct job *job,
	struct job_case *job_case,
	const char *name,
	const char *text,
	enum job_kind kind,
	const char *letters,
	unsigned result_bits)
{
	memset(job, 0, sizeof(*job));
	memset(job_case, 0, sizeof(*job_case));
	job_case->kind = kind;
	job->name = name;
	job->text = text;
	job->context = job_case;
	job->result_bits = result_bits;
	job->reference = job_reference;
	job->check_memory = job_check_memory;
	job->prepare = job_prepare;
	job_widths(job, letters);
}

/*
 * Runs the thread-local programs: the address of a thread-local symbol is the thread pointer (the word at %gs:0, which holds its own
 * address) plus the symbol's offset from it plus the offset into the object, for a symbol the module defines (local-exec) and for
 * one it does not (initial-exec, the offset read from the word the linker keeps), and a value stored through it is where that address is.
 * The machine gives the n-th thread-local symbol of the module the offset -0x40 * n.
 */
static void
test_program_tls(void)
{
	static const char *const local_address_text =
		"object $t size 16 align 4 global tls zero\n"
		"func $f global () -> i32 {\nb0:\n  v1 = globaladdr $t+4\n  ret v1\n}\n";
	static const char *const initial_address_text =
		"declare object $u tls\n"
		"func $f global () -> i32 {\nb0:\n  v1 = globaladdr $u+8\n  ret v1\n}\n";
	static const char *const local_store_text =
		"object $t size 16 align 4 global tls zero\n"
		"func $f global (i32 v1) -> i32 {\nb0:\n  store.i32 [$t+4], v1 align 4\n  v2 = load.i32 [$t+4] align 4\n  ret v2\n}\n";
	static const char *const initial_store_text =
		"declare object $u tls\n"
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = globaladdr $u\n  store.i32 [v2+4], v1 align 4\n  v3 = load.i32 [v2+4] align 4\n  ret v3\n}\n";
	static const char *const difference_text =
		"declare object $u tls\n"
		"object $t size 16 align 4 global tls zero\n"
		"func $f global () -> i32 {\nb0:\n  v1 = globaladdr $t\n  v2 = globaladdr $u\n  v3 = sub.i32 v1, v2\n  ret v3\n}\n";
	static const char *const initial_call_text =
		"declare object $u tls\n"
		"declare func $word\n"
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = globaladdr $u\n  v3 = call.i32 $word(i32 v1)\n  store.i32 [v2+4], v3 align 4\n  ret v3\n}\n";
	static const char *const local_call_text =
		"object $t size 16 align 4 global tls zero\n"
		"declare func $word\n"
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = globaladdr $t\n  v3 = call.i32 $word(i32 v1)\n  store.i32 [v2+4], v3 align 4\n  ret v3\n}\n";
	struct job_case job_case;
	struct job job;

	/* The address of a defined symbol and of an undefined one, with an offset into the object. */
	job_start(&job, &job_case, "local-exec address", local_address_text, JK_TLS_ADDRESS, "", 32);
	job_case.size = 1;
	job_case.offset = 4;
	job_run(&job);
	job_start(&job, &job_case, "initial-exec address", initial_address_text, JK_TLS_ADDRESS, "", 32);
	job_case.size = 1;
	job_case.offset = 8;
	job_run(&job);

	/* A value stored through the address is read back and is in the symbol's block. */
	job_start(&job, &job_case, "local-exec store and load", local_store_text, JK_TLS_STORE_LOAD, "w", 32);
	job_case.size = 1;
	job_run(&job);
	job_start(&job, &job_case, "initial-exec store and load", initial_store_text, JK_TLS_STORE_LOAD, "w", 32);
	job_case.size = 1;
	job_run(&job);

	/* Each symbol has its own offset: the second symbol is 0x40 below the first. */
	job_start(&job, &job_case, "two thread-local symbols", difference_text, JK_TLS_DIFFERENCE, "", 32);
	job_case.size = 2;
	job_case.count = 1;
	job_run(&job);

	/* The address is made before a call and used after it. */
	job_start(&job, &job_case, "initial-exec address across a call", initial_call_text, JK_TLS_CALL, "w", 32);
	job_case.size = 1;
	job_run(&job);
	job_start(&job, &job_case, "local-exec address across a call", local_call_text, JK_TLS_CALL, "w", 32);
	job_case.size = 1;
	job_run(&job);
}

/*
 * Runs the thread-local programs of a module that may go into a shared object (position independent, general-dynamic): the call that finds
 * the block returns the thread pointer plus the symbol's offset, the same address the executable's models make, whether the symbol is
 * defined here or not; the offset into the object is added to it; a value stored through the address is read back and is in the symbol's
 * block; two symbols are told apart; and the address made before a call is used after it.
 */
static void
test_program_tls_general_dynamic(void)
{
	static const char *const local_address_text =
		"object $t size 16 align 4 global tls zero\n"
		"func $f global () -> i32 {\nb0:\n  v1 = globaladdr $t+4\n  ret v1\n}\n";
	static const char *const undefined_address_text =
		"declare object $u tls\n"
		"func $f global () -> i32 {\nb0:\n  v1 = globaladdr $u+8\n  ret v1\n}\n";
	static const char *const store_text =
		"declare object $u tls\n"
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = globaladdr $u\n  store.i32 [v2+4], v1 align 4\n  v3 = load.i32 [v2+4] align 4\n  ret v3\n}\n";
	static const char *const difference_text =
		"declare object $u tls\n"
		"object $t size 16 align 4 global tls zero\n"
		"func $f global () -> i32 {\nb0:\n  v1 = globaladdr $t\n  v2 = globaladdr $u\n  v3 = sub.i32 v1, v2\n  ret v3\n}\n";
	static const char *const call_text =
		"declare object $u tls\n"
		"declare func $word\n"
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = globaladdr $u\n  v3 = call.i32 $word(i32 v1)\n  store.i32 [v2+4], v3 align 4\n  ret v3\n}\n";
	static const char *const live_text =
		"declare object $u tls\n"
		"func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = add.i32 v1, v2\n  v4 = globaladdr $u\n  v5 = add.i32 v3, v1\n  store.i32 [v4+4], v5 align 4\n  v6 = load.i32 [v4+4] align 4\n  v7 = add.i32 v6, v3\n  ret v7\n}\n";
	struct job_case job_case;
	struct job job;

	fixture_shared = 1;

	job_start(&job, &job_case, "general-dynamic address of a defined symbol", local_address_text, JK_TLS_ADDRESS, "", 32);
	job_case.size = 1;
	job_case.offset = 4;
	job_run(&job);
	job_start(&job, &job_case, "general-dynamic address of an undefined symbol", undefined_address_text, JK_TLS_ADDRESS, "", 32);
	job_case.size = 1;
	job_case.offset = 8;
	job_run(&job);
	job_start(&job, &job_case, "general-dynamic store and load", store_text, JK_TLS_STORE_LOAD, "w", 32);
	job_case.size = 1;
	job_run(&job);
	job_start(&job, &job_case, "two general-dynamic symbols", difference_text, JK_TLS_DIFFERENCE, "", 32);
	job_case.size = 2;
	job_case.count = 1;
	job_run(&job);
	job_start(&job, &job_case, "general-dynamic address across a call", call_text, JK_TLS_CALL, "w", 32);
	job_case.size = 1;
	job_run(&job);

	/* Values live across the call that finds the block survive it: they are not in the registers the call destroys. */
	job_start(&job, &job_case, "general-dynamic call with live values", live_text, JK_TLS_LIVE, "ww", 32);
	job_case.size = 1;
	job_run(&job);

	fixture_shared = 0;
}

/* Runs the memory programs: values of each width are stored through a pointer and read back, and their bytes are where a little-endian machine puts them. */
static void
test_program_memory(void)
{
	static const unsigned widths[4] = { 8, 16, 32, 64 };
	static const char letters[4] = { 'b', 'h', 'w', 'q' };
	static const unsigned offsets[4] = { 1, 3, 4, 6 };
	static const char *const subword_text =
		"func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n"
		"  store.i32 [v1+4], v2 align 4\n  v3 = load.i8 [v1+5] align 1\n  v4 = load.i16 [v1+6] align 2\n"
		"  v5 = zext.i32.i8 v3\n  v6 = sext.i32.i16 v4\n  v7 = shl.i32 v6, 8\n  v8 = add.i32 v5, v7\n  ret v8\n}\n";
	static const char *const partial_text =
		"func $f global (i32 v1, i32 v2, i8 v3, i16 v4) -> i32 {\nb0:\n"
		"  store.i32 [v1+8], v2 align 4\n  store.i8 [v1+9], v3 align 1\n  store.i16 [v1+10], v4 align 2\n"
		"  v5 = load.i32 [v1+8] align 4\n  ret v5\n}\n";
	static const char *const words_text =
		"func $f global (i32 v1, i32 v2, i32 v3) -> i64 {\nb0:\n"
		"  store.i32 [v1+8], v2 align 4\n  store.i32 [v1+12], v3 align 4\n  v4 = load.i64 [v1+8] align 4\n  ret v4\n}\n";
	static const char *const locals_text =
		"func $f global (i32 v1, i32 v2) -> i32 {\n  slot s0 size 4 align 4 taken\n  slot s1 size 4 align 4 taken\nb0:\n"
		"  v3 = slotaddr s0\n  v4 = slotaddr s1\n  store.i32 [v3+0], v1 align 4\n  store.i32 [v4+0], v2 align 4\n"
		"  v5 = load.i32 [v3+0] align 4\n  v6 = load.i32 [v4+0] align 4\n  v7 = sub.i32 v5, v6\n  ret v7\n}\n";
	static const char *const array_text[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {\n  slot s0 size 32 align 4 taken\nb0:\n",
		"  v3 = slotaddr s0\n  v4 = const.i32 0\n  v5 = copy.i32 v1\n  br b1\n",
		"b1:\n  v6 = icmp.ult.i32 v4, 8\n  cbr v6, b2, b3\n",
		"b2:\n  v7 = shl.i32 v4, 2\n  v8 = add.i32 v3, v7\n  store.i32 [v8+0], v5 align 4\n  v5 = add.i32 v5, v2\n  v4 = add.i32 v4, 1\n  br b1\n",
		"b3:\n  v9 = const.i32 0\n  v4 = const.i32 7\n  br b4\n",
		"b4:\n  v10 = icmp.sge.i32 v4, 0\n  cbr v10, b5, b6\n",
		"b5:\n  v11 = shl.i32 v4, 2\n  v12 = add.i32 v3, v11\n  v13 = load.i32 [v12+0] align 4\n  v14 = mul.i32 v9, 3\n  v9 = add.i32 v14, v13\n  v4 = sub.i32 v4, 1\n  br b4\n",
		"b6:\n  ret v9\n}\n",
		NULL
	};
	static const char *const global_text =
		"object $d size 32 align 4 global zero\n"
		"func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n"
		"  store.i32 [$d+4], v1 align 4\n  store.i32 [$d+12], v2 align 4\n  v3 = globaladdr $d+4\n"
		"  v4 = load.i32 [v3+8] align 4\n  v5 = load.i32 [$d+4] align 4\n  v6 = mul.i32 v4, 3\n  v7 = add.i32 v5, v6\n  ret v7\n}\n";
	static const unsigned copy_sizes[11] = { 1, 2, 3, 4, 5, 12, 13, 31, 32, 33, 40 };
	static const unsigned set_sizes[10] = { 1, 2, 3, 4, 5, 7, 13, 32, 33, 40 };
	struct job_case job_case;
	struct job job;
	struct zc_buf text;
	char letters_text[4];
	unsigned number;
	unsigned offset;

	/* Each width at offsets that are odd and even: the machine has no alignment rule, so nothing may rely on one. */
	for (number = 0;
	     number < 4;
	     number++) {
		for (offset = 0;
		     offset < 4;
		     offset++) {
			zc_buf_init(&text);
			zc_buf_printf(&text, "func $f global (i32 v1, i%u v2) -> i%u {\nb0:\n  store.i%u [v1+%u], v2 align 1\n  v3 = load.i%u [v1+%u] align 1\n  ret v3\n}\n",
				      widths[number], widths[number], widths[number], offsets[offset], widths[number], offsets[offset]);
			zc_buf_putc(&text, 0);
			letters_text[0] = 'w';
			letters_text[1] = letters[number];
			letters_text[2] = '\0';
			job_start(&job, &job_case, "store and load", (const char *)text.data, JK_STORE_LOAD, letters_text, widths[number]);
			job_case.bits = widths[number];
			job_case.offset = offsets[offset];
			job.uses_pointer = 1;
			job_run(&job);
			zc_buf_free(&text);
		}
	}

	/* A 64-bit value stored whole and read as its two words: the low word is at the lower address. */
	for (offset = 8;
	     offset <= 12;
	     offset += 4) {
		zc_buf_init(&text);
		zc_buf_printf(&text, "func $f global (i32 v1, i64 v2) -> i32 {\nb0:\n  store.i64 [v1+8], v2 align 4\n  v3 = load.i32 [v1+%u] align 4\n  ret v3\n}\n", offset);
		zc_buf_putc(&text, 0);
		job_start(&job, &job_case, "wide store, word load", (const char *)text.data, JK_WIDE_LOAD, "wq", 32);
		job_case.offset = offset;
		job.uses_pointer = 1;
		job_run(&job);
		zc_buf_free(&text);
	}

	/* Two words stored and read as a 64-bit value; a word stored and read back in pieces; pieces stored into a word. */
	job_start(&job, &job_case, "word stores, wide load", words_text, JK_WORDS_WIDE, "www", 64);
	job.uses_pointer = 1;
	job_run(&job);
	job_start(&job, &job_case, "word store, piece loads", subword_text, JK_SUBWORD, "ww", 32);
	job.uses_pointer = 1;
	job_run(&job);
	job_start(&job, &job_case, "piece stores, word load", partial_text, JK_PARTIAL, "wwbh", 32);
	job.uses_pointer = 1;
	job_run(&job);

	/* Local variables, a local array filled and hashed in loops, and an object with a symbol. */
	job_start(&job, &job_case, "local variables", locals_text, JK_LOCALS, "ww", 32);
	job_run(&job);
	job_start(&job, &job_case, "local array", "", JK_ARRAY, "ww", 32);
	job.lines = array_text;
	job_run(&job);
	job_start(&job, &job_case, "global object", global_text, JK_GLOBAL, "ww", 32);
	job_run(&job);

	/* Block copies of sizes that are inline pieces and sizes that call the library, between unaligned addresses. */
	for (number = 0;
	     number < 11;
	     number++) {
		zc_buf_init(&text);
		zc_buf_printf(&text, "func $f global (i32 v1, i32 v2, i32 v3) -> void {\nb0:\n  v4 = add.i32 v1, 3\n  v5 = add.i32 v2, 1\n  memcpy [v4], [v5] size %u align 1\n  ret\n}\n", copy_sizes[number]);
		zc_buf_putc(&text, 0);
		job_start(&job, &job_case, "block copy", (const char *)text.data, JK_MEMCPY, "www", 0);
		job_case.size = copy_sizes[number];
		job.uses_pointer = 2;
		job_run(&job);
		zc_buf_free(&text);
	}

	/* Block fills by a byte in a register and by a constant. */
	for (number = 0;
	     number < 10;
	     number++) {
		zc_buf_init(&text);
		zc_buf_printf(&text, "func $f global (i32 v1, i32 v2) -> void {\nb0:\n  v3 = add.i32 v1, 1\n  memset [v3], v2 size %u align 1\n  ret\n}\n", set_sizes[number]);
		zc_buf_putc(&text, 0);
		job_start(&job, &job_case, "block fill", (const char *)text.data, JK_MEMSET, "ww", 0);
		job_case.size = set_sizes[number];
		job.uses_pointer = 1;
		job_run(&job);
		zc_buf_free(&text);

		zc_buf_init(&text);
		zc_buf_printf(&text, "func $f global (i32 v1, i32 v2) -> void {\nb0:\n  v3 = add.i32 v1, 1\n  memset [v3], 165 size %u align 1\n  ret\n}\n", set_sizes[number]);
		zc_buf_putc(&text, 0);
		job_start(&job, &job_case, "block fill by a constant", (const char *)text.data, JK_MEMSET, "ww", 0);
		job_case.size = set_sizes[number];
		job_case.bits = 1;
		job.uses_pointer = 1;
		job_run(&job);
		zc_buf_free(&text);
	}
}

/* The cases of one switch program: the width of the selector, each case value with the result it returns, and the result of the default. */
struct job_switch {
	unsigned bits;
	unsigned count;
	uint64_t values[8];
	uint32_t results[8];
	uint32_t default_result;
};

/* Computes what a switch program returns. */
static int
job_switch_reference(
	const void *context,
	const uint64_t *arguments,
	uint64_t *result)
{
	const struct job_switch *table;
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

/* Runs one switch program on the values given. */
static void
job_run_switch(
	const struct job_switch *table,
	const uint64_t *values,
	unsigned value_count)
{
	struct job job;
	struct zc_buf text;
	unsigned number;
	char letters[2];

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
	letters[0] = 'w';
	if (table->bits == 8)
		letters[0] = 'b';
	else if (table->bits == 16)
		letters[0] = 'h';
	else if (table->bits == 64)
		letters[0] = 'q';

	letters[1] = '\0';
	memset(&job, 0, sizeof(job));
	job.name = "switch";
	job.text = (const char *)text.data;
	job_widths(&job, letters);
	job.result_bits = 32;
	job.reference = job_switch_reference;
	job.context = table;
	job.values0 = values;
	job.value_count0 = value_count;
	job_run(&job);
	zc_buf_free(&text);
}

/* Runs the switch programs: a dense switch is a jump table, a sparse or narrow one is a chain, a 64-bit one compares the halves. */
static void
test_program_switch(void)
{
	static const struct job_switch dense = {
		32, 5, { 1, 2, 3, 5, 6, 0, 0, 0 }, { 11, 22, 33, 55, 66, 0, 0, 0 }, 99
	};
	static const struct job_switch dense_from_zero = {
		32, 4, { 0, 1, 2, 3, 0, 0, 0, 0 }, { 5, 6, 7, 8, 0, 0, 0, 0 }, 4
	};
	static const struct job_switch dense_high = {
		32, 6, { 0x7ffffffeUL, 0x7fffffffUL, 0x80000000UL, 0x80000001UL, 0x80000002UL, 0x80000004UL, 0, 0 }, { 1, 2, 3, 4, 5, 6, 0, 0 }, 7
	};
	static const struct job_switch dense_top = {
		32, 4, { 0xfffffffcUL, 0xfffffffdUL, 0xfffffffeUL, 0xffffffffUL, 0, 0, 0, 0 }, { 1, 2, 3, 4, 0, 0, 0, 0 }, 7
	};
	static const struct job_switch sparse = {
		32, 4, { 1, 100, 1000, 100000, 0, 0, 0, 0 }, { 10, 20, 30, 40, 0, 0, 0, 0 }, 50
	};
	static const struct job_switch narrow = {
		8, 5, { 0, 1, 2, 3, 255, 0, 0, 0 }, { 5, 6, 7, 8, 9, 0, 0, 0 }, 4
	};
	static const struct job_switch narrow_table = {
		8, 4, { 250, 251, 252, 253, 0, 0, 0, 0 }, { 5, 6, 7, 8, 0, 0, 0, 0 }, 4
	};
	static const struct job_switch half = {
		16, 4, { 0, 1, 2, 3, 0, 0, 0, 0 }, { 5, 6, 7, 8, 0, 0, 0, 0 }, 4
	};
	static const struct job_switch wide = {
		64, 3, { 1, 0x100000002UL, 0xffffffff00000000UL, 0, 0, 0, 0, 0 }, { 1, 2, 3, 0, 0, 0, 0, 0 }, 9
	};
	static const uint64_t probes[] = {
		0, 1, 2, 3, 4, 5, 6, 7, 8, 100, 999, 1000, 1001, 100000, 100001, 249, 250, 251, 252, 253, 254, 255, 256, 0x80, 0xffUL, 0x1ffUL,
		0xfffffffcUL, 0xfffffffdUL, 0xfffffffeUL, 0xffffffffUL, 0x80000000UL, 0x7fffffffUL, 0x7ffffffeUL, 0x80000001UL, 0x80000002UL, 0x80000003UL, 0x80000004UL, 0x80000005UL, 0x100000000UL, 0x100000002UL,
		0x200000002UL, 0xffffffff00000000UL, 0xffffffff00000001UL, 0xffffffffffffffffUL
	};
	unsigned count;

	count = (unsigned)(sizeof(probes) / sizeof(probes[0]));
	job_run_switch(&dense, probes, count);
	job_run_switch(&dense_from_zero, probes, count);
	job_run_switch(&dense_high, probes, count);
	job_run_switch(&dense_top, probes, count);
	job_run_switch(&sparse, probes, count);
	job_run_switch(&narrow, probes, count);
	job_run_switch(&narrow_table, probes, count);
	job_run_switch(&half, probes, count);
	job_run_switch(&wide, probes, count);
}

/* Runs the call programs: arguments are stored at the stack pointer, a narrow one widened by its C signedness, results come back in eax and edx, and what the caller keeps in registers survives. */
static void
test_program_calls(void)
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
	static const char *const mix_text =
		"declare func $mix\n"
		"func $f global (i32 v1, i64 v2, i8 v3) -> i64 {\nb0:\n  v4 = call.i64 $mix(i32 v1, i64 v2, i8 v3)\n  ret v4\n}\n";
	static const char *const chain_text =
		"declare func $sum3\ndeclare func $word\n"
		"func $f global (i32 v1, i32 v2, i32 v3) -> i32 {\nb0:\n"
		"  v4 = call.i32 $sum3(i32 v1, i32 v2, i32 v3)\n  v5 = call.i32 $word(i32 v4)\n  v6 = call.i32 $sum3(i32 v5, i32 v1, i32 v4)\n  v7 = add.i32 v6, v2\n  ret v7\n}\n";
	static const char *const indirect_text =
		"declare func $word\n"
		"func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = copy.i32 $word\n  v4 = call.i32 v3(i32 v1)\n  v5 = call.i32 v3(i32 v2)\n  v6 = mul.i32 v4, v5\n  v7 = add.i32 v6, v1\n  ret v7\n}\n";
	static const char *const leaf_text =
		"func $leaf local (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = mul.i32 v1, 3\n  v4 = xor.i32 v2, v1\n  v5 = add.i32 v3, v4\n  ret v5\n}\n"
		"func $f global (i32 v1, i32 v2, i32 v3) -> i32 {\nb0:\n  v4 = call.i32 $leaf(i32 v1, i32 v2)\n  v5 = call.i32 $leaf(i32 v4, i32 v3)\n  v6 = add.i32 v5, v1\n  ret v6\n}\n";
	static const char *const heavy_text[] = {
		"func $heavy local (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8) -> i32 {\nb0:\n",
		"  v9 = mul.i32 v1, v2\n  v10 = mul.i32 v3, v4\n  v11 = mul.i32 v5, v6\n  v12 = mul.i32 v7, v8\n",
		"  v13 = add.i32 v9, v8\n  v14 = add.i32 v10, v7\n  v15 = xor.i32 v13, v14\n  v16 = xor.i32 v11, v6\n  v17 = add.i32 v12, v5\n",
		"  v18 = sub.i32 v16, v17\n  v19 = add.i32 v15, v18\n  v20 = add.i32 v19, v1\n  v21 = add.i32 v20, v2\n  v22 = add.i32 v21, v3\n  v23 = add.i32 v22, v4\n  ret v23\n}\n",
		"func $f global (i32 v1, i32 v2, i32 v3) -> i32 {\nb0:\n",
		"  v4 = xor.i32 v1, v2\n  v5 = xor.i32 v2, v3\n  v6 = xor.i32 v3, v1\n  v7 = add.i32 v1, v2\n  v8 = add.i32 v2, v3\n",
		"  v9 = call.i32 $heavy(i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8)\n  v10 = add.i32 v9, v1\n  ret v10\n}\n",
		NULL
	};
	static const char *const factorial_text =
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = and.i32 v1, 3\n  v3 = icmp.ule.i32 v2, 1\n  cbr v3, b1, b2\n"
		"b1:\n  ret 1\nb2:\n  v4 = sub.i32 v2, 1\n  v5 = call.i32 $f(i32 v4)\n  v6 = mul.i32 v5, v2\n  ret v6\n}\n";
	static const enum ir_ext sign_extension[1] = { IR_EXT_SIGN };
	static const enum ir_ext zero_extension[1] = { IR_EXT_ZERO };
	static const enum ir_ext mix_extension[3] = { IR_EXT_NONE, IR_EXT_NONE, IR_EXT_SIGN };
	struct job_case job_case;
	struct job job;
	struct zc_buf text;
	unsigned number;

	/* Three word arguments, a word result, and a use of the first argument after the call. */
	job_start(&job, &job_case, "call with three words", sum3_text, JK_CALL_SUM3, "www", 32);
	job_run(&job);

	/* A 64-bit argument and result: the low word comes first and the result is edx:eax. */
	job_start(&job, &job_case, "call with a wide value", wide_text, JK_CALL_WIDE, "qw", 64);
	job_run(&job);

	/* A narrow argument is widened by the caller as its C type says. */
	job_start(&job, &job_case, "call with a signed byte", byte_text, JK_CALL_BYTE_SIGNED, "b", 32);
	job.extensions = sign_extension;
	job.extension_count = 1;
	job_run(&job);
	job_start(&job, &job_case, "call with an unsigned byte", byte_text, JK_CALL_BYTE_UNSIGNED, "b", 32);
	job.extensions = zero_extension;
	job.extension_count = 1;
	job_run(&job);
	job_start(&job, &job_case, "call with a signed half", half_text, JK_CALL_HALF_SIGNED, "h", 32);
	job.extensions = sign_extension;
	job.extension_count = 1;
	job_run(&job);

	/* A narrow result is widened by the callee as its C type says. */
	job_start(&job, &job_case, "return of a signed byte", return_text, JK_CALL_RETURN_SIGNED, "w", 32);
	job.result_extension = IR_EXT_SIGN;
	job_run(&job);

	/* A word, a wide value and a narrow one together; ten words, which take more than the sixteen bytes the layout starts with. */
	job_start(&job, &job_case, "call with a mix", mix_text, JK_CALL_MIX, "wqb", 64);
	job.extensions = mix_extension;
	job.extension_count = 3;
	job_run(&job);

	zc_buf_init(&text);
	zc_buf_puts(&text, "declare func $many\nfunc $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8, i32 v9, i32 v10) -> i32 {\nb0:\n  v11 = call.i32 $many(");
	for (number = 1;
	     number <= 10;
	     number++)
		zc_buf_printf(&text, "%si32 v%u", number == 1 ? "" : ", ", number);

	zc_buf_puts(&text, ")\n  v12 = add.i32 v11, v1\n  ret v12\n}\n");
	zc_buf_putc(&text, 0);
	job_start(&job, &job_case, "call with ten words", (const char *)text.data, JK_CALL_MANY, "wwwwwwwwww", 32);
	job_run(&job);
	zc_buf_free(&text);

	/* Calls one after another with values kept across them; a call through a register; callees that are functions of the program. */
	job_start(&job, &job_case, "calls in a chain", chain_text, JK_CALL_CHAIN, "www", 32);
	job_run(&job);
	job_start(&job, &job_case, "call through a register", indirect_text, JK_CALL_INDIRECT, "ww", 32);
	job_run(&job);
	job_start(&job, &job_case, "call of a function of the program", leaf_text, JK_CALL_LEAF, "www", 32);
	job.callees[0] = "leaf";
	job_run(&job);
	job_start(&job, &job_case, "call of a function that uses every register", "", JK_CALL_HEAVY, "www", 32);
	job.lines = heavy_text;
	job.callees[0] = "heavy";
	job_run(&job);
	job_start(&job, &job_case, "call of itself", factorial_text, JK_CALL_FACTORIAL, "w", 32);
	job_run(&job);
}

/*
 * Runs the aggregate programs: an aggregate result goes through a hidden pointer that the callee pops with its return and
 * the caller puts the stack pointer back; an aggregate argument is copied into the argument area.
 */
static void
test_program_aggregates(void)
{
	static const char *const return12_text =
		"agg A0 size 12 align 4\n"
		"func $f global (i32 v1, i32 v2) -> blk A0 {\n  slot s0 size 12 align 4 taken\nb0:\n"
		"  v3 = slotaddr s0\n  store.i32 [v3+0], v1 align 4\n  store.i32 [v3+4], v2 align 4\n  v4 = add.i32 v1, v2\n  store.i32 [v3+8], v4 align 4\n  ret v3\n}\n";
	static const char *const return5_text =
		"agg A0 size 5 align 1\n"
		"func $f global (i32 v1, i32 v2) -> blk A0 {\n  slot s0 size 5 align 1 taken\nb0:\n"
		"  v3 = slotaddr s0\n  store.i32 [v3+0], v1 align 1\n  v4 = trunc.i8.i32 v2\n  store.i8 [v3+4], v4 align 1\n  ret v3\n}\n";
	static const char *const caller_mir_text[] = {
		"agg A0 size 12 align 4\n",
		"func $mk local (i32 v1) -> blk A0 {\n  slot s0 size 12 align 4 taken\nb0:\n",
		"  v2 = slotaddr s0\n  store.i32 [v2+0], v1 align 4\n  v3 = shl.i32 v1, 1\n  store.i32 [v2+4], v3 align 4\n  v4 = mul.i32 v1, 3\n  store.i32 [v2+8], v4 align 4\n  ret v2\n}\n",
		"func $f global (i32 v1, i32 v2) -> i32 {\n  slot s0 size 12 align 4 taken\n  slot s1 size 12 align 4 taken\nb0:\n",
		"  v3 = slotaddr s0\n  v4 = slotaddr s1\n  call.blk $mk(i32 v1) ret A0 [v3]\n  call.blk $mk(i32 v2) ret A0 [v4]\n",
		"  v5 = load.i32 [v3+0] align 4\n  v6 = load.i32 [v3+4] align 4\n  v7 = load.i32 [v3+8] align 4\n",
		"  v8 = load.i32 [v4+0] align 4\n  v9 = load.i32 [v4+4] align 4\n  v10 = load.i32 [v4+8] align 4\n",
		"  v11 = mul.i32 v6, 10\n  v12 = mul.i32 v7, 100\n  v13 = add.i32 v5, v11\n  v14 = add.i32 v13, v12\n",
		"  v15 = mul.i32 v9, 10\n  v16 = mul.i32 v10, 100\n  v17 = add.i32 v8, v15\n  v18 = add.i32 v17, v16\n  v19 = add.i32 v14, v18\n  ret v19\n}\n",
		NULL
	};
	static const char *const argument12_text =
		"agg A0 size 12 align 4\ndeclare func $agg12\n"
		"func $f global (i32 v1, i32 v2, i32 v3, i32 v4) -> i32 {\n  slot s0 size 12 align 4 taken\nb0:\n"
		"  v5 = slotaddr s0\n  store.i32 [v5+0], v1 align 4\n  store.i32 [v5+4], v2 align 4\n  store.i32 [v5+8], v3 align 4\n"
		"  v6 = call.i32 $agg12(blk A0 v5, i32 v4)\n  ret v6\n}\n";
	static const char *const argument5_text =
		"agg A0 size 5 align 1\ndeclare func $agg5\n"
		"func $f global (i32 v1, i32 v2, i32 v3) -> i32 {\n  slot s0 size 5 align 1 taken\nb0:\n"
		"  v4 = slotaddr s0\n  store.i32 [v4+0], v1 align 1\n  v6 = trunc.i8.i32 v2\n  store.i8 [v4+4], v6 align 1\n"
		"  v5 = call.i32 $agg5(blk A0 v4, i32 v3)\n  ret v5\n}\n";
	static const char *const parameter12_text =
		"agg A0 size 12 align 4\n"
		"func $f global (blk A0 s0, i32 v1) -> i32 {\n  slot s0 size 12 align 4 taken\nb0:\n"
		"  v2 = slotaddr s0\n  v3 = load.i32 [v2+0] align 4\n  v4 = load.i32 [v2+4] align 4\n  v5 = load.i32 [v2+8] align 4\n"
		"  v6 = mul.i32 v4, 3\n  v7 = mul.i32 v5, 5\n  v8 = add.i32 v3, v6\n  v9 = add.i32 v8, v7\n  v10 = add.i32 v9, v1\n  ret v10\n}\n";
	static const char *const parameter5_text =
		"agg A0 size 5 align 1\n"
		"func $f global (blk A0 s0, i32 v1) -> i32 {\n  slot s0 size 5 align 1 taken\nb0:\n"
		"  v2 = slotaddr s0\n  v3 = load.i32 [v2+0] align 1\n  v4 = load.i8 [v2+4] align 1\n  v5 = zext.i32.i8 v4\n"
		"  v6 = mul.i32 v5, 7\n  v7 = add.i32 v3, v6\n  v8 = add.i32 v7, v1\n  ret v8\n}\n";
	static const char *const parameter40_text =
		"agg A0 size 40 align 4\n"
		"func $f global (blk A0 s0, i32 v1) -> i32 {\n  slot s0 size 40 align 4 taken\nb0:\n"
		"  v2 = slotaddr s0\n  v3 = load.i32 [v2+0] align 4\n  v4 = load.i32 [v2+20] align 4\n  v5 = load.i32 [v2+36] align 4\n"
		"  v6 = mul.i32 v4, 3\n  v7 = mul.i32 v5, 5\n  v8 = add.i32 v3, v6\n  v9 = add.i32 v8, v7\n  v10 = add.i32 v9, v1\n  ret v10\n}\n";
	static const char *const forward_parameter_text =
		"agg A0 size 12 align 4\ndeclare func $agg12\n"
		"func $f global (blk A0 s0, i32 v1) -> i32 {\n  slot s0 size 12 align 4 taken\nb0:\n"
		"  v2 = slotaddr s0\n  v3 = call.i32 $agg12(blk A0 v2, i32 v1)\n  ret v3\n}\n";
	static const char *const forward_return_text =
		"agg A0 size 12 align 4\n"
		"func $mk local (i32 v1) -> blk A0 {\n  slot s0 size 12 align 4 taken\nb0:\n"
		"  v2 = slotaddr s0\n  store.i32 [v2+0], v1 align 4\n  v3 = shl.i32 v1, 1\n  store.i32 [v2+4], v3 align 4\n  v4 = mul.i32 v1, 3\n  store.i32 [v2+8], v4 align 4\n  ret v2\n}\n"
		"func $f global (i32 v1) -> blk A0 {\n  slot s0 size 12 align 4 taken\nb0:\n"
		"  v2 = slotaddr s0\n  call.blk $mk(i32 v1) ret A0 [v2]\n  ret v2\n}\n";
	struct job_case job_case;
	struct job job;
	struct zc_buf text;
	unsigned number;

	/* A callee that returns an aggregate of each kind of size: whole words, a size that is not a multiple of four, a size copied by the library. */
	job_start(&job, &job_case, "return of 12 bytes", return12_text, JK_AGG_RETURN, "ww", 0);
	job_case.size = 12;
	job.hidden = 1;
	job_run(&job);
	job_start(&job, &job_case, "return of 5 bytes", return5_text, JK_AGG_RETURN, "ww", 0);
	job_case.size = 5;
	job.hidden = 1;
	job_run(&job);

	zc_buf_init(&text);
	zc_buf_puts(&text, "agg A0 size 40 align 4\nfunc $f global (i32 v1, i32 v2) -> blk A0 {\n  slot s0 size 40 align 4 taken\nb0:\n  v3 = slotaddr s0\n  v4 = copy.i32 v1\n");
	for (number = 0;
	     number < 10;
	     number++)
		zc_buf_printf(&text, "  store.i32 [v3+%u], v4 align 4\n  v4 = add.i32 v4, v2\n", 4 * number);

	zc_buf_puts(&text, "  ret v3\n}\n");
	zc_buf_putc(&text, 0);
	job_start(&job, &job_case, "return of 40 bytes", (const char *)text.data, JK_AGG_RETURN, "ww", 0);
	job_case.size = 40;
	job.hidden = 1;
	job_run(&job);
	zc_buf_free(&text);

	/* A callee of the program that returns an aggregate, called twice, and the result passed on. */
	job_start(&job, &job_case, "call of a function that returns an aggregate", "", JK_AGG_CALLER_MIR, "ww", 32);
	job.lines = caller_mir_text;
	job.callees[0] = "mk";
	job_run(&job);
	job_start(&job, &job_case, "pass on an aggregate result", forward_return_text, JK_AGG_FORWARD_RETURN, "w", 0);
	job.callees[0] = "mk";
	job.hidden = 1;
	job_run(&job);

	/* A function of C that returns an aggregate of 12 bytes and of 40. */
	for (number = 0;
	     number < 2;
	     number++) {
		zc_buf_init(&text);
		zc_buf_printf(&text, "agg A0 size %u align 4\ndeclare func $%s\nfunc $f global (i32 v1, i32 v2) -> i32 {\n  slot s0 size %u align 4 taken\nb0:\n",
			      number == 0 ? 12U : 40U, number == 0 ? "mkagg" : "mkbig", number == 0 ? 12U : 40U);
		zc_buf_printf(&text, "  v3 = slotaddr s0\n  call.blk $%s(i32 v1) ret A0 [v3]\n", number == 0 ? "mkagg" : "mkbig");
		zc_buf_printf(&text, "  v4 = load.i32 [v3+0] align 4\n  v5 = load.i32 [v3+%u] align 4\n  v6 = load.i32 [v3+%u] align 4\n",
			      number == 0 ? 4U : 16U, number == 0 ? 8U : 36U);
		zc_buf_puts(&text, "  v7 = mul.i32 v5, 10\n  v8 = mul.i32 v6, 100\n  v9 = add.i32 v4, v7\n  v10 = add.i32 v9, v8\n  v11 = add.i32 v10, v2\n  ret v11\n}\n");
		zc_buf_putc(&text, 0);
		job_start(&job, &job_case, "call of a function of C that returns an aggregate", (const char *)text.data, JK_AGG_CALLER_HOST, "ww", 32);
		job_case.size = number == 0 ? 12 : 40;
		job_run(&job);
		zc_buf_free(&text);
	}

	/* Aggregates passed by value to a function of C: the bytes are copied into the argument area and the argument after them is where the rounded size puts it. */
	job_start(&job, &job_case, "pass of 12 bytes", argument12_text, JK_AGG_ARGUMENT, "wwww", 32);
	job_case.size = 12;
	job_run(&job);
	job_start(&job, &job_case, "pass of 5 bytes", argument5_text, JK_AGG_ARGUMENT, "www", 32);
	job_case.size = 5;
	job_run(&job);

	zc_buf_init(&text);
	zc_buf_puts(&text, "agg A0 size 40 align 4\ndeclare func $agg40\nfunc $f global (i32 v1, i32 v2, i32 v3) -> i32 {\n  slot s0 size 40 align 4 taken\nb0:\n  v4 = slotaddr s0\n  v5 = copy.i32 v1\n");
	for (number = 0;
	     number < 10;
	     number++)
		zc_buf_printf(&text, "  store.i32 [v4+%u], v5 align 4\n  v5 = add.i32 v5, v2\n", 4 * number);

	zc_buf_puts(&text, "  v6 = call.i32 $agg40(blk A0 v4, i32 v3)\n  ret v6\n}\n");
	zc_buf_putc(&text, 0);
	job_start(&job, &job_case, "pass of 40 bytes", (const char *)text.data, JK_AGG_ARGUMENT, "www", 32);
	job_case.size = 40;
	job_run(&job);
	zc_buf_free(&text);

	/* Aggregate parameters: the bytes are in the argument area of the caller, and a parameter can be passed on. */
	job_start(&job, &job_case, "parameter of 12 bytes", parameter12_text, JK_AGG_PARAMETER, "aw", 32);
	job.argument_bits[0] = JOB_AGGREGATE + 12;
	job_case.size = 12;
	job_run(&job);
	job_start(&job, &job_case, "parameter of 5 bytes", parameter5_text, JK_AGG_PARAMETER, "aw", 32);
	job.argument_bits[0] = JOB_AGGREGATE + 5;
	job_case.size = 5;
	job_run(&job);
	job_start(&job, &job_case, "parameter of 40 bytes", parameter40_text, JK_AGG_PARAMETER, "aw", 32);
	job.argument_bits[0] = JOB_AGGREGATE + 40;
	job_case.size = 40;
	job_run(&job);
	job_start(&job, &job_case, "pass on a parameter", forward_parameter_text, JK_AGG_FORWARD_PARAMETER, "aw", 32);
	job.argument_bits[0] = JOB_AGGREGATE + 12;
	job_run(&job);
}

/* Runs the programs that return and receive a _Complex float: the two parts travel in edx:eax, and the aligned slots of a frame hold 16. */
static void
test_program_complex_float(void)
{
	static const char *const return_text =
		"agg A0 size 8 align 4 complex leaves 0:f32 4:f32\n"
		"func $f global (i32 v1, i32 v2) -> blk A0 {\n  slot s0 size 8 align 4 taken\nb0:\n"
		"  v3 = slotaddr s0\n  store.i32 [v3+0], v1 align 4\n  store.i32 [v3+4], v2 align 4\n  ret v3\n}\n";
	static const char *const call_host_text =
		"agg A0 size 8 align 4 complex leaves 0:f32 4:f32\n"
		"declare func $cf\n"
		"func $f global (i32 v1, i32 v2) -> i32 {\n  slot s0 size 8 align 4 taken\nb0:\n"
		"  v3 = slotaddr s0\n  call.blk $cf(i32 v1) ret A0 [v3]\n"
		"  v4 = load.i32 [v3+0] align 4\n  v5 = load.i32 [v3+4] align 4\n  v6 = mul.i32 v5, 7\n  v7 = add.i32 v4, v6\n  v8 = add.i32 v7, v2\n  ret v8\n}\n";
	static const char *const forward_host_text =
		"agg A0 size 8 align 4 complex leaves 0:f32 4:f32\n"
		"declare func $cf\n"
		"func $f global (i32 v1, i32 v2) -> blk A0 {\n  slot s0 size 8 align 4 taken\nb0:\n"
		"  v3 = slotaddr s0\n  call.blk $cf(i32 v1) ret A0 [v3]\n  ret v3\n}\n";
	static const char *const call_mir_text =
		"agg A0 size 8 align 4 complex leaves 0:f32 4:f32\n"
		"func $mk local (i32 v1) -> blk A0 {\n  slot s0 size 8 align 4 taken\nb0:\n"
		"  v2 = slotaddr s0\n  store.i32 [v2+0], v1 align 4\n  v3 = mul.i32 v1, 2\n  v4 = add.i32 v3, 1\n  store.i32 [v2+4], v4 align 4\n  ret v2\n}\n"
		"func $f global (i32 v1, i32 v2) -> i32 {\n  slot s0 size 8 align 4 taken\nb0:\n"
		"  v3 = slotaddr s0\n  call.blk $mk(i32 v1) ret A0 [v3]\n"
		"  v4 = load.i32 [v3+0] align 4\n  v5 = load.i32 [v3+4] align 4\n  v6 = mul.i32 v5, 10\n  v7 = add.i32 v4, v6\n  ret v7\n}\n";
	static const char *const aligned_text =
		"declare func $word\n"
		"func $f global (i32 v1) -> i32 {\n  slot s0 size 24 align 16 taken\n  slot s1 size 4 align 4 taken\nb0:\n"
		"  v2 = call.i32 $word(i32 v1)\n  v3 = slotaddr s0\n  v4 = slotaddr s1\n  v5 = and.i32 v3, 15\n"
		"  store.i32 [v4+0], v2 align 4\n  v6 = load.i32 [v4+0] align 4\n  v7 = mul.i32 v5, 1000\n  v8 = add.i32 v6, v7\n  ret v8\n}\n";
	struct job_case job_case;
	struct job job;

	/* A function that returns a _Complex float: the parts are in eax and edx, nothing is popped and eax is not an address. */
	job_start(&job, &job_case, "return of a complex float", return_text, JK_CX_RETURN, "ww", 64);
	job_run(&job);

	/* A function of C that returns one, called and its parts used; the same result passed on; a function of the program as the callee. */
	job_start(&job, &job_case, "call of a function of C that returns a complex float", call_host_text, JK_CX_CALL_HOST, "ww", 32);
	job_run(&job);
	job_start(&job, &job_case, "pass on a complex float result", forward_host_text, JK_CX_FORWARD_HOST, "ww", 64);
	job_run(&job);
	job_start(&job, &job_case, "call of a function of the program that returns a complex float", call_mir_text, JK_CX_CALL_MIR, "ww", 32);
	job.callees[0] = "mk";
	job_run(&job);

	/* A 24-byte slot aligned to 16 beside a smaller one, with a call: the entry has esp + 4 a multiple of 4 only, and the address of each slot is still aligned. */
	job_start(&job, &job_case, "aligned slot of 24 bytes", aligned_text, JK_ALIGNED, "w", 32);
	job.misalign = 1;
	job_run(&job);
}

/* Runs the programs that keep more values than the machine has registers and the ones that need a frame of their own: spills, saved registers, alignment. */
static void
test_program_spills(void)
{
	static const char *const heavy64_text =
		"func $f global (i64 v1, i64 v2, i64 v3, i64 v4) -> i64 {\nb0:\n"
		"  v5 = add.i64 v1, v2\n  v6 = sub.i64 v3, v4\n  v7 = xor.i64 v5, v6\n  v8 = and.i64 v1, v4\n  v9 = or.i64 v2, v3\n"
		"  v10 = add.i64 v7, v8\n  v11 = sub.i64 v10, v9\n  v12 = xor.i64 v11, v1\n  ret v12\n}\n";
	static const char *const call_text =
		"declare func $sum3\n"
		"func $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6) -> i32 {\nb0:\n"
		"  v7 = call.i32 $sum3(i32 v1, i32 v2, i32 v3)\n  v8 = call.i32 $sum3(i32 v4, i32 v5, i32 v6)\n  v9 = mul.i32 v7, v8\n"
		"  v10 = add.i32 v9, v1\n  v11 = add.i32 v10, v2\n  v12 = add.i32 v11, v3\n  v13 = add.i32 v12, v4\n  v14 = add.i32 v13, v5\n  v15 = add.i32 v14, v6\n  v16 = add.i32 v15, v7\n  ret v16\n}\n";
	static const char *const aligned_text =
		"declare func $word\n"
		"func $f global (i32 v1) -> i32 {\n  slot s0 size 16 align 16 taken\n  slot s1 size 8 align 8 taken\nb0:\n"
		"  v2 = call.i32 $word(i32 v1)\n  v3 = slotaddr s0\n  v4 = slotaddr s1\n  v5 = and.i32 v3, 15\n  v6 = and.i32 v4, 7\n  v7 = or.i32 v5, v6\n"
		"  store.i32 [v3+0], v2 align 4\n  v8 = load.i32 [v3+0] align 4\n  v9 = mul.i32 v7, 1000\n  v10 = add.i32 v8, v9\n  ret v10\n}\n";
	struct job_case job_case;
	struct job job;
	struct zc_buf text;

	/* Ten words and five products live at the same time. */
	zc_buf_init(&text);
	zc_buf_puts(&text, "func $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8, i32 v9, i32 v10) -> i32 {\nb0:\n"
		   "  v11 = mul.i32 v1, v2\n  v12 = mul.i32 v3, v4\n  v13 = mul.i32 v5, v6\n  v14 = mul.i32 v7, v8\n  v15 = mul.i32 v9, v10\n"
		   "  v16 = add.i32 v11, v10\n  v17 = add.i32 v12, v9\n  v18 = xor.i32 v16, v17\n  v19 = xor.i32 v13, v8\n  v20 = add.i32 v14, v7\n"
		   "  v21 = sub.i32 v19, v20\n  v22 = add.i32 v18, v21\n  v23 = xor.i32 v15, v6\n  v24 = add.i32 v22, v23\n");
	zc_buf_puts(&text, "  v25 = add.i32 v24, v1\n  v26 = add.i32 v25, v2\n  v27 = add.i32 v26, v3\n  v28 = add.i32 v27, v4\n  v29 = add.i32 v28, v5\n  ret v29\n}\n");
	zc_buf_putc(&text, 0);
	job_start(&job, &job_case, "ten words live at once", (const char *)text.data, JK_HEAVY10, "wwwwwwwwww", 32);
	job.spills = 1;
	job_run(&job);
	zc_buf_free(&text);

	/* Eight words of four 64-bit values, which take twice the registers. */
	job_start(&job, &job_case, "four 64-bit values live at once", heavy64_text, JK_HEAVY64, "qqqq", 64);
	job.spills = 1;
	job_run(&job);

	/* Values kept in registers across two calls, with a frame that holds what does not fit. */
	job_start(&job, &job_case, "values kept across two calls", call_text, JK_HEAVY_CALL, "wwwwww", 32);
	job.spills = 1;
	job_run(&job);

	/* Slots that the frame must align to 8 and 16, beside a call that needs the stack pointer aligned. */
	job_start(&job, &job_case, "aligned slots and a call", aligned_text, JK_ALIGNED, "w", 32);
	job.misalign = 1;
	job_run(&job);
}

/* Runs the variadic programs: a call that passes more than it names, and a function that reads the arguments after its names. */
static void
test_program_variadic(void)
{
	static const char *const call_text =
		"declare func $vsum\n"
		"func $f global (i32 v1, i32 v2, i32 v3) -> i32 {\nb0:\n  v4 = call.i32 $vsum(i32 3, i32 v1, i32 v2, i32 v3) fixed 1 variadic\n  ret v4\n}\n";
	static const char *const wide_text =
		"declare func $vwide\n"
		"func $f global (i64 v1, i64 v2) -> i64 {\nb0:\n  v3 = call.i64 $vwide(i32 2, i64 v1, i64 v2) fixed 1 variadic\n  ret v3\n}\n";
	static const char *const sum_text =
		"func $f global (i32 v1, ...) -> i32 {\n  slot s0 size 4 align 4 taken\nb0:\n"
		"  v2 = slotaddr s0\n  vastart [v2]\n  v3 = and.i32 v1, 3\n  v4 = const.i32 0\n  v5 = const.i32 0\n  br b1\n"
		"b1:\n  v6 = icmp.ult.i32 v5, v3\n  cbr v6, b2, b3\n"
		"b2:\n  v7 = vaarg.i32 [v2]\n  v4 = add.i32 v4, v7\n  v5 = add.i32 v5, 1\n  br b1\n"
		"b3:\n  vaend [v2]\n  ret v4\n}\n";
	static const char *const i64_text =
		"func $f global (i32 v1, ...) -> i64 {\n  slot s0 size 4 align 4 taken\nb0:\n"
		"  v2 = slotaddr s0\n  vastart [v2]\n  v3 = and.i32 v1, 1\n  v4 = add.i32 v3, 1\n  v5 = const.i32 0\n  v6 = const.i64 0\n  br b1\n"
		"b1:\n  v7 = icmp.ult.i32 v5, v4\n  cbr v7, b2, b3\n"
		"b2:\n  v8 = vaarg.i64 [v2]\n  v6 = add.i64 v6, v8\n  v5 = add.i32 v5, 1\n  br b1\n"
		"b3:\n  vaend [v2]\n  ret v6\n}\n";
	static const char *const block_text =
		"agg A0 size 12 align 4\n"
		"func $f global (i32 v1, ...) -> i32 {\n  slot s0 size 4 align 4 taken\n  slot s1 size 12 align 4 taken\nb0:\n"
		"  v2 = slotaddr s0\n  v3 = slotaddr s1\n  vastart [v2]\n  vaarg.blk A0 [v2], [v3]\n  v4 = vaarg.i32 [v2]\n  vaend [v2]\n"
		"  v5 = load.i32 [v3+0] align 4\n  v6 = load.i32 [v3+4] align 4\n  v7 = load.i32 [v3+8] align 4\n"
		"  v8 = mul.i32 v6, 2\n  v9 = mul.i32 v7, 3\n  v10 = mul.i32 v4, 5\n  v11 = add.i32 v1, v5\n  v12 = add.i32 v11, v8\n  v13 = add.i32 v12, v9\n  v14 = add.i32 v13, v10\n  ret v14\n}\n";
	struct job_case job_case;
	struct job job;

	/* Calls that pass words and 64-bit values after the named argument. */
	job_start(&job, &job_case, "variadic call of words", call_text, JK_VA_CALL, "www", 32);
	job_run(&job);
	job_start(&job, &job_case, "variadic call of 64-bit values", wide_text, JK_VA_WIDE, "qq", 64);
	job_run(&job);

	/* Functions that read the arguments after the named one: words, 64-bit values, and an aggregate followed by a word. */
	job_start(&job, &job_case, "reading variadic words", sum_text, JK_VA_SUM, "wwww", 32);
	job_run(&job);
	job_start(&job, &job_case, "reading variadic 64-bit values", i64_text, JK_VA_I64, "wqq", 64);
	job_run(&job);
	job_start(&job, &job_case, "reading a variadic aggregate", block_text, JK_VA_BLOCK, "waw", 32);
	job.argument_bits[1] = JOB_AGGREGATE + 12;
	job_run(&job);
}

/* Runs the floating-point programs: a float or a double is passed on the stack, comes back on the x87 stack or in the integer registers, and is dropped from the x87 stack when nobody wants it. */
static void
test_program_floats(void)
{
	static const char *const pass64_text = "func $f global (f64 v1) -> f64 {\nb0:\n  ret v1\n}\n";
	static const char *const pass32_text = "func $f global (f32 v1) -> f32 {\nb0:\n  ret v1\n}\n";
	static const char *const dsum_text =
		"declare func $dsum\n"
		"func $f global (f64 v1, f64 v2) -> f64 {\nb0:\n  v3 = call.f64 $dsum(f64 v1, f64 v2)\n  ret v3\n}\n";
	static const char *const dmix_text =
		"declare func $dmix\n"
		"func $f global (f32 v1, i32 v2, f64 v3) -> f64 {\nb0:\n  v4 = call.f64 $dmix(f32 v1, i32 v2, f64 v3)\n  ret v4\n}\n";
	static const char *const fhalf_text =
		"declare func $fhalf\n"
		"func $f global (f32 v1) -> f32 {\nb0:\n  v2 = call.f32 $fhalf(f32 v1)\n  ret v2\n}\n";
	static const char *const drop_text =
		"declare func $dsum\n"
		"func $f global (f64 v1, f64 v2) -> i32 {\nb0:\n  v3 = call.f64 $dsum(f64 v1, f64 v2)\n  ret 42\n}\n";
	static const char *const twice_text =
		"declare func $dsum\n"
		"func $twice local (f64 v1) -> f64 {\nb0:\n  ret v1\n}\n"
		"func $f global (f64 v1) -> f64 {\nb0:\n  v2 = call.f64 $twice(f64 v1)\n  v3 = call.f64 $dsum(f64 v2, f64 v1)\n  ret v3\n}\n";
	static const char *const sdsum_text =
		"declare func $sdsum\n"
		"func $f global (f64 v1, f64 v2) -> f64 {\nb0:\n  v3 = call.f64 $sdsum(f64 v1, f64 v2)\n  ret v3\n}\n";
	static const char *const sfhalf_text =
		"declare func $sfhalf\n"
		"func $f global (f32 v1) -> f32 {\nb0:\n  v2 = call.f32 $sfhalf(f32 v1)\n  ret v2\n}\n";
	struct job_case job_case;
	struct job job;

	/* With the x87: a value passes through, comes back from a call, and a result nobody uses is popped. */
	job_start(&job, &job_case, "return of a double", pass64_text, JK_FP_PASS64, "q", 64);
	job.result_fp = 1;
	job_run(&job);
	job_start(&job, &job_case, "return of a float", pass32_text, JK_FP_PASS32, "w", 32);
	job.result_fp = 1;
	job_run(&job);
	job_start(&job, &job_case, "call that returns a double", dsum_text, JK_FP_DSUM, "qq", 64);
	job.result_fp = 1;
	job_run(&job);
	job_start(&job, &job_case, "call with a float, a word and a double", dmix_text, JK_FP_DMIX, "wwq", 64);
	job.result_fp = 1;
	job_run(&job);
	job_start(&job, &job_case, "call that returns a float", fhalf_text, JK_FP_FHALF, "w", 32);
	job.result_fp = 1;
	job_run(&job);
	job_start(&job, &job_case, "call whose double result is dropped", drop_text, JK_FP_DROP, "qq", 32);
	job_run(&job);
	job_start(&job, &job_case, "call of a function of the program that returns a double", twice_text, JK_FP_TWICE, "q", 64);
	job.callees[0] = "twice";
	job.result_fp = 1;
	job_run(&job);

	/* With software floating point the same values travel in the integer registers. */
	job_start(&job, &job_case, "soft return of a double", pass64_text, JK_SFP_PASS64, "q", 64);
	job.soft = 1;
	job_run(&job);
	job_start(&job, &job_case, "soft call that returns a double", sdsum_text, JK_SFP_DSUM, "qq", 64);
	job.soft = 1;
	job_run(&job);
	job_start(&job, &job_case, "soft call that returns a float", sfhalf_text, JK_SFP_FHALF, "w", 32);
	job.soft = 1;
	job_run(&job);
}


/* Sets what a job of the atomic programs needs: two pointers, many inputs with the edges of each width among them, and the object's place. */
static void
atomic_job_start(
	struct job *job,
	struct job_case *job_case,
	const char *name,
	const char *text,
	enum job_kind kind,
	const char *letters,
	unsigned bits)
{
	static const unsigned offsets[3] = { 5, 6, 8 };

	job_start(job, job_case, name, text, kind, letters, bits);
	job_case->bits = bits;
	job_case->offset = offsets[bits / 16];
	job->uses_pointer = 2;
	job->runs = 160;
	job->edges = 1;
}

/* How many atomic programs there were and how many runs of them, in each form. */
static unsigned long atomic_program_count;
static unsigned long atomic_program_runs[JOB_FORMS];

/* Runs the programs of the atomic operations: each width, each operation and order, in the forms with registers allocated and in position-independent code. */
static void
test_program_atomics(void)
{
	static const unsigned widths[3] = { 8, 16, 32 };
	static const char letters[3] = { 'b', 'h', 'w' };
	static const char *const operations[6] = { "xchg", "add", "sub", "and", "or", "xor" };
	static const char *const orders[3] = { "relaxed", "acq_rel", "seq_cst" };
	static const char *const load_orders[3] = { "relaxed", "acquire", "seq_cst" };
	static const char *const store_orders[3] = { "relaxed", "release", "seq_cst" };
	static const char *const fence_text =
		"func $f global (i32 v1, i32 v2, i32 v3) -> i32 {\nb0:\n"
		"  v4 = add.i32 v1, 8\n  fence relaxed\n  store.i32 [v4], v3 align 4\n  fence seq_cst\n  fence.signal seq_cst\n  fence acquire\n  fence release\n"
		"  fence acq_rel\n  v5 = load.i32 [v4] align 4\n  fence seq_cst\n  ret v5\n}\n";
	static const char *const spill_lines[] = {
		"func $f global (i32 v1, i32 v2, i8 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8, i32 v9, i32 v10) -> i32 {",
		"b0:",
		"  v11 = add.i32 v1, 5",
		"  v12 = mul.i32 v4, v5",
		"  v13 = mul.i32 v6, v7",
		"  v14 = mul.i32 v8, v9",
		"  v15 = xor.i32 v10, v4",
		"  v19 = add.i32 v2, 3",
		"  v16 = atomic.rmw.and.i8 [v11], v3 seq_cst",
		"  v17 = atomic.rmw.add.i8 [v11], v3 seq_cst",
		"  v18 = cmpxchg.i8 [v11], [v19], v3 seq_cst seq_cst",
		"  v20 = zext.i32.i8 v16",
		"  v21 = zext.i32.i8 v17",
		"  v22 = add.i32 v12, v13",
		"  v23 = add.i32 v22, v14",
		"  v24 = add.i32 v23, v15",
		"  v25 = add.i32 v24, v20",
		"  v26 = add.i32 v25, v21",
		"  v27 = add.i32 v26, v18",
		"  v28 = add.i32 v27, v4",
		"  v29 = add.i32 v28, v5",
		"  v30 = add.i32 v29, v6",
		"  v31 = add.i32 v30, v7",
		"  v32 = add.i32 v31, v8",
		"  v33 = add.i32 v32, v9",
		"  v34 = add.i32 v33, v10",
		"  ret v34",
		"}",
		NULL
	};
	static const uint32_t constants[3] = { 200, 0x9a35U, 0x80000001UL };
	struct job_case job_case;
	struct job job;
	struct zc_buf text;
	char operand_letters[8];
	unsigned long count_before;
	unsigned long runs_before[JOB_FORMS];
	unsigned width;
	unsigned operation;
	unsigned order;
	unsigned unused;
	unsigned form;
	int64_t signed_constant;

	/* The counts before, so that the programs of this test are counted apart. */
	count_before = job_count;
	for (form = 0;
	     form < JOB_FORMS;
	     form++)
		runs_before[form] = job_form_runs[form];

	/* The programs are for a 486: the instructions of its set, which the later CPUs share. */
	fixture_level = 4;

	for (width = 0;
	     width < 3;
	     width++) {
		/* Loads of every order read the object whole, and the bytes beside it are not touched. */
		for (order = 0;
		     order < 3;
		     order++) {
			zc_buf_init(&text);
			zc_buf_printf(&text, "func $f global (i32 v1, i32 v2) -> i%u {\nb0:\n  v3 = add.i32 v1, %u\n  v4 = atomic.load.i%u [v3] %s\n  ret v4\n}\n",
				      widths[width], widths[width] == 8 ? 5U : (widths[width] == 16 ? 6U : 8U), widths[width], load_orders[order]);
			zc_buf_putc(&text, 0);
			atomic_job_start(&job, &job_case, "atomic load", (const char *)text.data, JK_ATOMIC_LOAD, "ww", widths[width]);
			job_run(&job);
			zc_buf_free(&text);

			/* A store of every order, read back. */
			zc_buf_init(&text);
			zc_buf_printf(&text, "func $f global (i32 v1, i32 v2, i%u v3) -> i%u {\nb0:\n  v4 = add.i32 v1, %u\n  atomic.store.i%u [v4], v3 %s\n  v5 = load.i%u [v4] align 1\n  ret v5\n}\n",
				      widths[width], widths[width], widths[width] == 8 ? 5U : (widths[width] == 16 ? 6U : 8U), widths[width], store_orders[order], widths[width]);
			zc_buf_putc(&text, 0);
			operand_letters[0] = 'w';
			operand_letters[1] = 'w';
			operand_letters[2] = letters[width];
			operand_letters[3] = '\0';
			atomic_job_start(&job, &job_case, "atomic store", (const char *)text.data, JK_ATOMIC_STORE, operand_letters, widths[width]);
			job_run(&job);
			zc_buf_free(&text);
		}

		/* Every operation, the old value returned or ignored. */
		for (operation = 0;
		     operation < 6;
		     operation++) {
			for (unused = 0;
			     unused < 2;
			     unused++) {
				zc_buf_init(&text);
				zc_buf_printf(&text, "func $f global (i32 v1, i32 v2, i%u v3) -> i%u {\nb0:\n  v4 = add.i32 v1, %u\n  v5 = atomic.rmw.%s.i%u [v4], v3 %s\n",
					      widths[width], widths[width], widths[width] == 8 ? 5U : (widths[width] == 16 ? 6U : 8U), operations[operation], widths[width], orders[(operation + unused) % 3]);
				if (unused)
					zc_buf_printf(&text, "  v6 = atomic.load.i%u [v4] seq_cst\n  ret v6\n}\n", widths[width]);
				else
					zc_buf_puts(&text, "  ret v5\n}\n");

				zc_buf_putc(&text, 0);
				atomic_job_start(&job, &job_case, "atomic read-modify-write", (const char *)text.data, JK_ATOMIC_RMW, operand_letters, widths[width]);
				job_case.count = operation;
				job_case.size = unused;
				job_run(&job);
				zc_buf_free(&text);
			}

			/* The operand a constant of the text. */
			signed_constant = sim_signed(constants[width], widths[width]);
			for (unused = 0;
			     unused < 2;
			     unused++) {
				zc_buf_init(&text);
				zc_buf_printf(&text, "func $f global (i32 v1, i32 v2) -> i%u {\nb0:\n  v3 = add.i32 v1, %u\n  v4 = atomic.rmw.%s.i%u [v3], %ld seq_cst\n",
					      widths[width], widths[width] == 8 ? 5U : (widths[width] == 16 ? 6U : 8U), operations[operation], widths[width], (long)signed_constant);
				if (unused)
					zc_buf_printf(&text, "  v5 = atomic.load.i%u [v3] seq_cst\n  ret v5\n}\n", widths[width]);
				else
					zc_buf_puts(&text, "  ret v4\n}\n");

				zc_buf_putc(&text, 0);
				atomic_job_start(&job, &job_case, "atomic read-modify-write by a constant", (const char *)text.data, JK_ATOMIC_RMW, "ww", widths[width]);
				job_case.count = operation;
				job_case.size = unused;
				job_case.has_constant = 1;
				job_case.constant = constants[width];
				job_run(&job);
				zc_buf_free(&text);
			}
		}

		/* A compare-and-exchange that succeeds half of the time, and a loop of them that multiplies. */
		zc_buf_init(&text);
		zc_buf_printf(&text, "func $f global (i32 v1, i32 v2, i%u v3) -> i32 {\nb0:\n  v4 = add.i32 v1, %u\n  v5 = add.i32 v2, 3\n  v6 = cmpxchg.i%u [v4], [v5], v3 seq_cst seq_cst\n  ret v6\n}\n",
			      widths[width], widths[width] == 8 ? 5U : (widths[width] == 16 ? 6U : 8U), widths[width]);
		zc_buf_putc(&text, 0);
		atomic_job_start(&job, &job_case, "compare and exchange", (const char *)text.data, JK_ATOMIC_CAS, operand_letters, widths[width]);
		job.result_bits = 32;
		job.runs = 240;
		job_run(&job);
		zc_buf_free(&text);

		zc_buf_init(&text);
		if (widths[width] == 32) {
			zc_buf_printf(&text, "func $f global (i32 v1, i32 v2, i32 v3) -> i32 {\nb0:\n  v4 = add.i32 v1, 8\n  v5 = add.i32 v2, 3\n  v6 = atomic.load.i32 [v4] seq_cst\n  br b1\n"
				      "b1:\n  v7 = mul.i32 v6, v3\n  store.i32 [v5], v6 align 1\n  v8 = cmpxchg.i32 [v4], [v5], v7 seq_cst seq_cst\n  cbr v8, b3, b2\n"
				      "b2:\n  v6 = load.i32 [v5] align 1\n  br b1\nb3:\n  ret v7\n}\n");
		} else {
			zc_buf_printf(&text, "func $f global (i32 v1, i32 v2, i%u v3) -> i%u {\nb0:\n  v4 = add.i32 v1, %u\n  v5 = add.i32 v2, 3\n  v6 = atomic.load.i%u [v4] seq_cst\n  br b1\n",
				      widths[width], widths[width], widths[width] == 8 ? 5U : 6U, widths[width]);
			zc_buf_printf(&text, "b1:\n  v7 = zext.i32.i%u v6\n  v8 = zext.i32.i%u v3\n  v9 = mul.i32 v7, v8\n  v10 = trunc.i%u.i32 v9\n  store.i%u [v5], v6 align 1\n",
				      widths[width], widths[width], widths[width], widths[width]);
			zc_buf_printf(&text, "  v11 = cmpxchg.i%u [v4], [v5], v10 seq_cst seq_cst\n  cbr v11, b3, b2\n", widths[width]);
			zc_buf_printf(&text, "b2:\n  v6 = load.i%u [v5] align 1\n  br b1\nb3:\n  ret v10\n}\n", widths[width]);
		}

		zc_buf_putc(&text, 0);
		atomic_job_start(&job, &job_case, "multiply by a loop of compare and exchange", (const char *)text.data, JK_ATOMIC_MUL, operand_letters, widths[width]);
		job_run(&job);
		zc_buf_free(&text);
	}

	/* Fences of every order between a store and a load. */
	atomic_job_start(&job, &job_case, "fences", fence_text, JK_ATOMIC_FENCE, "www", 32);
	job_case.offset = 8;
	job_run(&job);

	/* Bytes of three atomic operations in a function that keeps more values live than there are registers. */
	atomic_job_start(&job, &job_case, "atomic bytes under register pressure", "", JK_ATOMIC_SPILL, "wwbwwwwwww", 8);
	job.lines = spill_lines;
	job_case.offset = 5;
	job.spills = 1;
	job_run(&job);

	fixture_level = 0;

	/* What this test ran, in each form. */
	atomic_program_count += job_count - count_before;
	for (form = 0;
	     form < JOB_FORMS;
	     form++)
		atomic_program_runs[form] += job_form_runs[form] - runs_before[form];
}

/* The signature of the 8-byte atomic programs: two pointers, the operand, the expected value, the starting value and the seed. */
#define ATOMIC8_SIGNATURE	"func $f global (i32 v1, i32 v2, i64 v3, i64 v4, i64 v5, i64 v6)"

/* Sets what a job of the 8-byte atomic programs needs: two pointers, many inputs, and the place of the objects in their windows. */
static void
atomic8_job_start(
	struct job *job,
	struct job_case *job_case,
	const char *name,
	const char *text,
	enum job_kind kind,
	unsigned result_bits)
{
	job_start(job, job_case, name, text, kind, "wwqqqq", result_bits);
	job_case->bits = 64;
	job_case->offset = ATOMIC8_AT;
	job->uses_pointer = 2;
	job->runs = 160;
	job->edges = 1;
}

/* Runs the programs of the 8-byte atomic operations of a 586: each kind and order, with the x87 and without, a carry between the words, and values kept across the access. */
static void
test_program_atomics8(void)
{
	static const char *const operations[6] = { "xchg", "add", "sub", "and", "or", "xor" };
	static const char *const orders[3] = { "relaxed", "acq_rel", "seq_cst" };
	static const char *const load_orders[3] = { "relaxed", "acquire", "seq_cst" };
	static const char *const store_orders[3] = { "relaxed", "release", "seq_cst" };
	static const uint32_t constants[2] = { 1, 0xffffffffUL };
	struct job_case job_case;
	struct job job;
	struct zc_buf text;
	unsigned long count_before;
	unsigned long runs_before[JOB_FORMS];
	unsigned operation;
	unsigned order;
	unsigned variant;
	unsigned form;

	/* The counts before, so that the programs of this test are counted apart. */
	count_before = job_count;
	for (form = 0;
	     form < JOB_FORMS;
	     form++)
		runs_before[form] = job_form_runs[form];

	/* The programs are for a 586, which has CMPXCHG8B. */
	fixture_level = 5;

	/* A load and a store of every order, with the x87 and then in software floating point. */
	for (variant = 0;
	     variant < 2;
	     variant++) {
		for (order = 0;
		     order < 3;
		     order++) {
			zc_buf_init(&text);
			zc_buf_printf(&text, ATOMIC8_SIGNATURE " -> i64 {\nb0:\n  v7 = add.i32 v1, 8\n  v8 = atomic.load.i64 [v7] %s\n  ret v8\n}\n", load_orders[order]);
			zc_buf_putc(&text, 0);
			atomic8_job_start(&job, &job_case, "8-byte atomic load", (const char *)text.data, JK_ATOMIC8_LOAD, 64);
			job.soft = (int)variant;
			job_run(&job);
			zc_buf_free(&text);

			zc_buf_init(&text);
			zc_buf_printf(&text, ATOMIC8_SIGNATURE " -> i64 {\nb0:\n  v7 = add.i32 v1, 8\n  atomic.store.i64 [v7], v3 %s\n  v8 = load.i64 [v7] align 8\n  ret v8\n}\n", store_orders[order]);
			zc_buf_putc(&text, 0);
			atomic8_job_start(&job, &job_case, "8-byte atomic store", (const char *)text.data, JK_ATOMIC8_STORE, 64);
			job.soft = (int)variant;
			job_run(&job);
			zc_buf_free(&text);
		}
	}

	/* Every operation, the old value returned, the object read afterwards, and a value made before the access and used after it. */
	for (operation = 0;
	     operation < 6;
	     operation++) {
		for (variant = 0;
		     variant < 3;
		     variant++) {
			zc_buf_init(&text);
			zc_buf_printf(&text, ATOMIC8_SIGNATURE " -> i64 {\nb0:\n  v7 = add.i32 v1, 8\n");
			if (variant == 2)
				zc_buf_puts(&text, "  v8 = add.i64 v3, 1\n");

			zc_buf_printf(&text, "  v9 = atomic.rmw.%s.i64 [v7], v3 %s\n", operations[operation], orders[(operation + variant) % 3]);
			if (variant == 0)
				zc_buf_puts(&text, "  ret v9\n}\n");
			else if (variant == 1)
				zc_buf_puts(&text, "  v10 = atomic.load.i64 [v7] seq_cst\n  ret v10\n}\n");
			else
				zc_buf_puts(&text, "  v10 = add.i64 v9, v8\n  ret v10\n}\n");

			zc_buf_putc(&text, 0);
			atomic8_job_start(&job, &job_case, "8-byte atomic read-modify-write", (const char *)text.data, JK_ATOMIC8_RMW, 64);
			job_case.count = operation;
			job_case.size = variant;
			job_run(&job);
			zc_buf_free(&text);
		}

		/* The operand a constant of the text: 1, which carries from the low word to the high, and a full word. */
		for (variant = 0;
		     variant < 2;
		     variant++) {
			zc_buf_init(&text);
			zc_buf_printf(&text, ATOMIC8_SIGNATURE " -> i64 {\nb0:\n  v7 = add.i32 v1, 8\n  v9 = atomic.rmw.%s.i64 [v7], %lu seq_cst\n  ret v9\n}\n",
				      operations[operation], (unsigned long)constants[variant]);
			zc_buf_putc(&text, 0);
			atomic8_job_start(&job, &job_case, "8-byte atomic read-modify-write by a constant", (const char *)text.data, JK_ATOMIC8_RMW, 64);
			job_case.count = operation;
			job_case.has_constant = 1;
			job_case.constant = constants[variant];
			job_run(&job);
			zc_buf_free(&text);
		}
	}

	/* A compare-and-exchange that succeeds half of the time. */
	zc_buf_init(&text);
	zc_buf_puts(&text, ATOMIC8_SIGNATURE " -> i32 {\nb0:\n  v7 = add.i32 v1, 8\n  v8 = add.i32 v2, 8\n  v9 = cmpxchg.i64 [v7], [v8], v3 seq_cst seq_cst\n  ret v9\n}\n");
	zc_buf_putc(&text, 0);
	atomic8_job_start(&job, &job_case, "8-byte compare and exchange", (const char *)text.data, JK_ATOMIC8_CAS, 32);
	job.runs = 240;
	job_run(&job);
	zc_buf_free(&text);

	fixture_level = 0;

	/* What this test ran, in each form. */
	atomic_program_count += job_count - count_before;
	for (form = 0;
	     form < JOB_FORMS;
	     form++)
		atomic_program_runs[form] += job_form_runs[form] - runs_before[form];
}

/*
 * Position-independent code: every symbol is reached from the table whose start ebx holds, the function sets ebx up first
 * when it reaches one, and a function that reaches none does not.
 *
 * A symbol bound here ($loc, local; $h, a local function) is a distance from the table (a symbol operand with ebx as its
 * base, written @GOTOFF).  Another (the exported object $pub, the undeclared $ext) is read from its slot of the table
 * (the "got" reference with ebx as its base) and then accessed through the register.  A call to a symbol bound here is
 * direct and one to any other goes through the PLT ("call").
 */
static void
test_lower_pic(void)
{
	static const char *const symbols_ir[] = {
		"object $loc size 16 align 4 local zero",
		"object $pub size 16 align 4 global zero",
		"declare object $ext",
		"declare func $g",
		"func $h local (i32 v1) -> i32 {",
		"b0:",
		"  ret v1",
		"}",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $loc+4",
		"  v2 = globaladdr $pub+4",
		"  v3 = load.i32 [$loc+8] align 4",
		"  v4 = load.i32 [$pub+0] align 4",
		"  store.i32 [$ext+12], v3 align 4",
		"  v5 = call.i32 $g(i32 v3)",
		"  v6 = call.i32 $h(i32 v4)",
		"  v7 = add.i32 v1, v2",
		"  v8 = add.i32 v5, v6",
		"  v9 = add.i32 v7, v8",
		"  ret v9",
		"}",
		NULL
	};
	static const char *const symbols_expected[] = {
		"0: GOT_BASE %ebx.4",
		"0: JMP b1",
		"1: LEA v0.4, [$loc+%ebx+4 pcrel].4",
		"1: MOV v1.4, [$pub+%ebx+0 got].4",
		"1: ADD v1.4, $4",
		"1: MOV v2.4, [$loc+%ebx+8 pcrel].4",
		"1: MOV v9.4, [$pub+%ebx+0 got].4",
		"1: MOV v3.4, [v9+0].4",
		"1: MOV v10.4, [$ext+%ebx+0 got].4",
		"1: MOV [v10+12].4, v2.4",
		"1: MOV [%esp+0].4, v2.4",
		"1: CALL $g+0 call, {stack=16}",
		"1: MOV v4.4, %eax.4",
		"1: MOV [%esp+0].4, v3.4",
		"1: CALL $h+0 pcrel, {stack=16}",
		"1: MOV v5.4, %eax.4",
		"1: MOV v6.4, v0.4",
		"1: ADD v6.4, v1.4",
		"1: MOV v7.4, v4.4",
		"1: ADD v7.4, v5.4",
		"1: MOV v8.4, v6.4",
		"1: ADD v8.4, v7.4",
		"1: MOV %eax.4, v8.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const bare_ir[] = {
		"object $loc size 16 align 4 local zero",
		"declare func $g",
		"func $h local (i32 v1) -> i32 {",
		"b0:",
		"  ret v1",
		"}",
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = call.i32 $h(i32 v1)",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const bare_expected[] = {
		"0: MOV v0.4, [%ebp+8].4",
		"0: JMP b1",
		"1: MOV [%esp+0].4, v0.4",
		"1: CALL $h+0 pcrel, {stack=16}",
		"1: MOV v1.4, %eax.4",
		"1: MOV %eax.4, v1.4",
		"1: RET mask=1",
		NULL
	};

	static const char *const folded_ir[] = {
		"object $loc size 16 align 4 local zero",
		"object $pub size 16 align 4 global zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $pub+4",
		"  v2 = load.i32 [v1+8] align 4",
		"  v3 = globaladdr $loc+4",
		"  v4 = load.i32 [v3+8] align 4",
		"  v5 = add.i32 v2, v4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const folded_expected[] = {
		"0: GOT_BASE %ebx.4",
		"0: JMP b1",
		"1: MOV v0.4, [$pub+%ebx+0 got].4",
		"1: ADD v0.4, $4",
		"1: MOV v1.4, [v0+8].4",
		"1: MOV v3.4, [$loc+%ebx+12 pcrel].4",
		"1: MOV v4.4, v1.4",
		"1: ADD v4.4, v3.4",
		"1: MOV %eax.4, v4.4",
		"1: RET mask=1",
		NULL
	};

	fixture_pic = 1;
	expect_function_with("pic folded", folded_ir, "f", 0, 0, folded_expected);
	expect_function_with("pic symbols", symbols_ir, "f", 0, 0, symbols_expected);
	expect_function_with("pic bare", bare_ir, "f", 0, 0, bare_expected);
	fixture_pic = 0;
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
	test_lower_pic();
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
	test_lower_regparm();
	test_complex_float_return_isel();
	test_lower_block_memory();
	test_lower_alloca_and_stack();
	test_lower_variadic();
	test_lower_constant_address();
	test_lower_hard_float_moves();
	test_lower_soft_float_moves();
	test_lower_runtime_calls();
	test_tls_local_exec();
	test_tls_initial_exec();
	test_tls_offset();
	test_tls_folded_load();
	test_tls_general_dynamic();
	test_lower_refusals();
	test_atomic_load_store_486();
	test_atomic_rmw_486();
	test_cmpxchg_486();
	test_fence_all_levels();
	test_lower_asm();
	test_atomic_386_not_selected();
	test_atomic8_586_isel();
	test_atomic_pic_ops();
	test_lower_frame_pointer();
	test_operand_info_every_opcode();
	test_successors();
	test_register_classes();
	test_lower_allocates_with_target_tables();
	test_pair_semantics();
	test_word_semantics();
	test_program_memory();
	test_program_switch();
	test_program_calls();
	test_program_aggregates();
	test_program_complex_float();
	test_program_spills();
	test_program_variadic();
	test_program_floats();
	test_program_atomics();
	test_program_atomics8();
	test_program_tls();

	/* The same programs as position-independent code: every symbol is reached from the table whose start the function puts in ebx, and a call through the PLT needs it there. */
	job_pic = 1;
	test_program_memory();
	test_program_switch();
	test_program_calls();
	test_program_aggregates();
	test_program_spills();
	test_program_variadic();
	test_program_floats();
	test_program_atomics();
	test_program_atomics8();
	test_program_tls();
	test_program_tls_general_dynamic();
	job_pic = 0;
	test_every_ir_opcode_covered();

	/* The semantic tests must have run the functions they build, on enough inputs. */
	printf("  semantic tests: %lu functions, %lu runs\n", semantic_functions, semantic_runs);
	CHECK(semantic_functions > 800);
	CHECK(semantic_runs > 150000);

	/* The programs that call, switch, copy and spill must have run in every form, on enough inputs. */
	printf("  program tests: %lu programs, %lu runs (lowered %lu, allocated with a frame %lu, with hints %lu)\n", job_count, job_runs, job_form_runs[0], job_form_runs[1], job_form_runs[2]);
	CHECK(job_count > 100);
	CHECK(job_form_runs[0] > 40000);
	CHECK(job_form_runs[1] > 40000);
	CHECK(job_form_runs[2] > 40000);
	printf("  position-independent programs: %lu runs\n", job_pic_runs);

	/* The atomic programs must have run in every form, as lowered and as allocated, on enough inputs (the position-independent ones are counted too). */
	printf("  atomic programs: %lu programs, %lu runs (lowered %lu, allocated with a frame %lu, with hints %lu)\n", atomic_program_count, atomic_program_runs[0] + atomic_program_runs[1] + atomic_program_runs[2],
	       atomic_program_runs[0], atomic_program_runs[1], atomic_program_runs[2]);
	CHECK(atomic_program_count >= 190);
	CHECK(atomic_program_runs[0] > 30000);
	CHECK(atomic_program_runs[1] > 30000);
	CHECK(atomic_program_runs[2] > 30000);
	CHECK(job_pic_runs > 80000);

	/* Prints the summary line the test runner reads. */
	status = check_report("test_i386_isel");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
