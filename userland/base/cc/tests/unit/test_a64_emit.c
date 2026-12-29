/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the arm64 assembly text.
 *
 * Each test builds a machine function by hand with physical registers, writes
 * it as assembly text and compares the text with lines written by hand from
 * the assembler syntax of the instructions.  "@F" in an expected line stands
 * for the number of the function's symbol, which is part of every label.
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


/* One machine function under test, the module whose symbols it names and the memory that holds them. */
struct fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	uint32_t function_symbol;	/* the module's index of "f", the function under test */
	uint32_t data_symbol;		/* the module's index of "g", an object the code refers to */
};

/* Starts a module with the function "f" and the object "g", and an empty machine function for "f". */
static void
fixture_open(
	struct fixture *fx)
{
	/* The module of the arm64 target and its two symbols. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_a64_emit", stderr);
	ir_module_init(&fx->module, &zc_target_arm64, &fx->diag);
	fx->function_symbol = ir_symbol_get(&fx->module, "f", IR_SYM_FUNCTION);
	fx->data_symbol = ir_symbol_get(&fx->module, "g", IR_SYM_OBJECT);

	/* The machine function, with its entry block. */
	zc_arena_init(&fx->arena, 0);
	cg_func_init(&fx->func, &fx->arena, "f");
	fx->block = cg_block_new(&fx->func);
}

/* Frees what a fixture holds. */
static void
fixture_close(
	struct fixture *fx)
{
	/* The function first, since its arena holds its tables. */
	cg_func_free(&fx->func);
	zc_arena_free(&fx->arena);
	ir_module_free(&fx->module);
}

/* Appends an instruction of up to three operands to a block. */
static void
add_inst(
	struct cg_block *block,
	uint32_t opcode,
	unsigned count,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* The operands go in written order. */
	inst = cg_append(block, opcode, count, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends an instruction with two operands. */
static void
add2(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	/* The third operand is unused. */
	add_inst(block, opcode, 2, first, second, cg_opd_none());
}

/* Appends an instruction with three operands. */
static void
add3(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	/* All three operands are used. */
	add_inst(block, opcode, 3, first, second, third);
}

/* Appends a return. */
static void
add_return(
	struct cg_block *block)
{
	/* The return's operand is the mask of the registers it returns in. */
	add_inst(block, A64_RET, 1, cg_opd_imm(0, 4), cg_opd_none(), cg_opd_none());
}

/* Appends a load or store whose memory operand is a base register and a displacement. */
static void
add_access(
	struct cg_block *block,
	uint32_t opcode,
	cg_reg reg,
	unsigned reg_size,
	cg_reg base,
	int64_t disp,
	unsigned access_size)
{
	/* The register, then the memory operand. */
	add2(block, opcode, cg_opd_reg(reg, reg_size), cg_opd_mem(base, CG_REG_NONE, 1, disp, access_size));
}

/* Writes lines (ended by NULL) into a text, each ended by a newline, with "@F" replaced by the function's symbol number. */
static void
expand_lines(
	struct zc_buf *out,
	const char *const *lines,
	unsigned function_number)
{
	const char *text;
	size_t number;

	/* Each line, with its marker replaced. */
	for (number = 0;
	     lines[number] != NULL;
	     number++) {
		text = lines[number];
		while (*text != '\0') {
			if (text[0] == '@' && text[1] == 'F') {
				zc_buf_printf(out, "%u", function_number);
				text += 2;
			} else {
				zc_buf_putc(out, *text);
				text++;
			}
		}

		zc_buf_putc(out, '\n');
	}

	zc_buf_putc(out, 0);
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

/* Writes the machine function as text and compares it with the expected lines. */
static void
expect_text(
	const char *name,
	struct fixture *fx,
	const char *const *expected_lines)
{
	struct zc_buf actual;
	struct zc_buf expected;

	/* The text of the body. */
	zc_buf_init(&actual);
	zc_buf_init(&expected);
	a64_emit_body(&fx->func, &fx->module, &actual);
	zc_buf_putc(&actual, 0);

	/* The hand-written text. */
	expand_lines(&expected, expected_lines, fx->function_symbol);
	compare_text(name, (const char *)actual.data, (const char *)expected.data);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
}

/* Checks a64 emit registers: the names of the registers by size, and the registers inside instructions. */
static void
test_a64_emit_registers(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tmov\tx0, x1",
		"\tmov\tw2, w3",
		"\tadd\tx29, sp, #16",
		"\tsub\tsp, sp, #32",
		"\tadd\tw0, w1, w2",
		"\torr\tx0, xzr, #-16",
		"\torr\tw1, wzr, #4278255360",
		"\tmovz\tx0, #4660",
		"\tmovk\tx0, #22136, lsl #16",
		"\tmovn\tw0, #0",
		"\tmovn\tx3, #255, lsl #48",
		"\tsxtb\tx0, w1",
		"\tsxtb\tw0, w1",
		"\tsxth\tx2, w3",
		"\tsxtw\tx4, w5",
		"\tsxtw\tx6, w7",
		"\tuxtb\tw0, w1",
		"\tuxtb\tw0, w1",
		"\tuxth\tw6, w7",
		"\tmov\tw8, w9",
		"\tfmov\td0, d1",
		"\tfmov\ts2, s3",
		"\tret",
		NULL
	};
	struct fixture fx;
	char name[8];
	unsigned number;

	/* Every general register has an x and a w name, and the V registers an s, a d and a q name. */
	for (number = 0;
	     number < 31;
	     number++) {
		sprintf(name, "x%u", number);
		CHECK_STR(a64_register_name((cg_reg)(A64_X0 + number), 8), name);
		sprintf(name, "w%u", number);
		CHECK_STR(a64_register_name((cg_reg)(A64_X0 + number), 4), name);
	}

	for (number = 0;
	     number < 32;
	     number++) {
		sprintf(name, "s%u", number);
		CHECK_STR(a64_register_name((cg_reg)(A64_V0 + number), 4), name);
		sprintf(name, "d%u", number);
		CHECK_STR(a64_register_name((cg_reg)(A64_V0 + number), 8), name);
		sprintf(name, "q%u", number);
		CHECK_STR(a64_register_name((cg_reg)(A64_V0 + number), 16), name);
	}

	/* The stack pointer and the zero register share a hardware number and have names of their own. */
	CHECK_STR(a64_register_name(A64_SP, 8), "sp");
	CHECK_STR(a64_register_name(A64_SP, 4), "wsp");
	CHECK_STR(a64_register_name(A64_XZR, 8), "xzr");
	CHECK_STR(a64_register_name(A64_XZR, 4), "wzr");

	/* The register operands of instructions are written by their size, with the zero register and sp as the forms need them. */
	fixture_open(&fx);
	add2(fx.block, A64_MOV, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8));
	add2(fx.block, A64_MOV, cg_opd_reg(A64_X2, 4), cg_opd_reg(A64_X3, 4));
	add3(fx.block, A64_ADD, cg_opd_reg(A64_X29, 8), cg_opd_reg(A64_SP, 8), cg_opd_imm(16, 8));
	add3(fx.block, A64_SUB, cg_opd_reg(A64_SP, 8), cg_opd_reg(A64_SP, 8), cg_opd_imm(32, 8));
	add3(fx.block, A64_ADD, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_X1, 4), cg_opd_reg(A64_X2, 4));
	add2(fx.block, A64_ORR_IMM_ZR, cg_opd_reg(A64_X0, 8), cg_opd_imm(-16, 8));
	add2(fx.block, A64_ORR_IMM_ZR, cg_opd_reg(A64_X1, 4), cg_opd_imm(4278255360L, 4));
	add3(fx.block, A64_MOVZ, cg_opd_reg(A64_X0, 8), cg_opd_imm(4660, 8), cg_opd_imm(0, 8));
	add3(fx.block, A64_MOVK, cg_opd_reg(A64_X0, 8), cg_opd_imm(22136, 8), cg_opd_imm(16, 8));
	add3(fx.block, A64_MOVN, cg_opd_reg(A64_X0, 4), cg_opd_imm(0, 8), cg_opd_imm(0, 8));
	add3(fx.block, A64_MOVN, cg_opd_reg(A64_X3, 8), cg_opd_imm(255, 8), cg_opd_imm(48, 8));

	/* A sign extension writes x or w as the result needs, and always reads w; the unsigned ones write w. */
	add2(fx.block, A64_SXTB, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 4));
	add2(fx.block, A64_SXTB, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_X1, 4));
	add2(fx.block, A64_SXTH, cg_opd_reg(A64_X2, 8), cg_opd_reg(A64_X3, 4));
	add2(fx.block, A64_SXTW, cg_opd_reg(A64_X4, 8), cg_opd_reg(A64_X5, 4));
	add2(fx.block, A64_SXTW, cg_opd_reg(A64_X6, 8), cg_opd_reg(A64_X7, 8));
	add2(fx.block, A64_UXTB, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_X1, 4));
	add2(fx.block, A64_UXTB, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 4));
	add2(fx.block, A64_UXTH, cg_opd_reg(A64_X6, 4), cg_opd_reg(A64_X7, 4));
	add2(fx.block, A64_UXTW, cg_opd_reg(A64_X8, 8), cg_opd_reg(A64_X9, 4));
	add2(fx.block, A64_FMOV, cg_opd_reg(A64_V0, 8), cg_opd_reg(A64_V1, 8));
	add2(fx.block, A64_FMOV, cg_opd_reg(A64_V2, 4), cg_opd_reg(A64_V3, 4));
	add_return(fx.block);
	expect_text("registers", &fx, expected);
	fixture_close(&fx);
}

/* Checks a64 emit memory forms: the scaled and unscaled mnemonics by displacement, the sizes of loads and stores, register offsets and pairs. */
static void
test_a64_emit_memory_forms(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tldr\tx0, [x1]",
		"\tldr\tx0, [x1, #8]",
		"\tldr\tw0, [x1, #16380]",
		"\tldr\tx0, [x1, #32760]",
		"\tldur\tx0, [x1, #-8]",
		"\tldur\tx0, [x1, #3]",
		"\tldur\tw0, [x1, #-256]",
		"\tldur\tw0, [x1, #255]",
		"\tldrb\tw0, [x1, #4095]",
		"\tldurb\tw0, [x1, #-1]",
		"\tldrh\tw0, [x1, #8190]",
		"\tldurh\tw0, [x1, #8192]",
		"\tldurh\tw0, [x1, #3]",
		"\tldrsb\tx0, [x1]",
		"\tldrsb\tw0, [x1, #5]",
		"\tldrsh\tx0, [x1, #2]",
		"\tldrsw\tx0, [x1, #4]",
		"\tldursw\tx0, [x1, #-4]",
		"\tstrb\tw0, [x1]",
		"\tstrh\tw0, [x1, #2]",
		"\tstr\tw0, [x1, #4]",
		"\tstr\tx0, [sp, #16]",
		"\tstur\tx0, [sp, #-32]",
		"\tsturb\tw2, [sp, #-1]",
		"\tsturh\tw2, [sp, #1]",
		"\tstr\txzr, [x1]",
		"\tstr\twzr, [x1, #4]",
		"\tldr\ts0, [x1, #4]",
		"\tldr\td0, [x1, #8]",
		"\tldr\tq0, [x1, #16]",
		"\tldr\tq0, [x1, #65520]",
		"\tstr\tq1, [x1]",
		"\tldur\td0, [x1, #-8]",
		"\tstr\td8, [x29, #16]",
		"\tldr\tx0, [x1, x2]",
		"\tldr\tx0, [x1, x2, lsl #3]",
		"\tldr\tw0, [x1, x2, lsl #2]",
		"\tldrb\tw0, [x1, x2]",
		"\tstr\td0, [x1, x2, lsl #3]",
		"\tldp\tx29, x30, [sp]",
		"\tstp\tx29, x30, [sp, #16]",
		"\tstp\tx19, x20, [x29, #-16]",
		"\tret",
		NULL
	};
	struct fixture fx;

	/* Scaled: a displacement that is a multiple of the access size up to 4095 units. */
	fixture_open(&fx);
	add_access(fx.block, A64_LDR, A64_X0, 8, A64_X1, 0, 8);
	add_access(fx.block, A64_LDR, A64_X0, 8, A64_X1, 8, 8);
	add_access(fx.block, A64_LDR, A64_X0, 4, A64_X1, 16380, 4);
	add_access(fx.block, A64_LDR, A64_X0, 8, A64_X1, 32760, 8);

	/* Unscaled: any other displacement, which must then be -256 to 255. */
	add_access(fx.block, A64_LDR, A64_X0, 8, A64_X1, -8, 8);
	add_access(fx.block, A64_LDR, A64_X0, 8, A64_X1, 3, 8);
	add_access(fx.block, A64_LDR, A64_X0, 4, A64_X1, -256, 4);
	add_access(fx.block, A64_LDR, A64_X0, 4, A64_X1, 255, 4);

	/* Bytes and halves. */
	add_access(fx.block, A64_LDR, A64_X0, 4, A64_X1, 4095, 1);
	add_access(fx.block, A64_LDR, A64_X0, 4, A64_X1, -1, 1);
	add_access(fx.block, A64_LDR, A64_X0, 4, A64_X1, 8190, 2);
	add_access(fx.block, A64_LDR, A64_X0, 4, A64_X1, 8192, 2);
	add_access(fx.block, A64_LDR, A64_X0, 4, A64_X1, 3, 2);

	/* A third operand of 1 asks for a load that extends its value to the register. */
	add_inst(fx.block, A64_LDR, 3, cg_opd_reg(A64_X0, 8), cg_opd_mem(A64_X1, CG_REG_NONE, 1, 0, 1), cg_opd_imm(1, 4));
	add_inst(fx.block, A64_LDR, 3, cg_opd_reg(A64_X0, 4), cg_opd_mem(A64_X1, CG_REG_NONE, 1, 5, 1), cg_opd_imm(1, 4));
	add_inst(fx.block, A64_LDR, 3, cg_opd_reg(A64_X0, 8), cg_opd_mem(A64_X1, CG_REG_NONE, 1, 2, 2), cg_opd_imm(1, 4));
	add_inst(fx.block, A64_LDR, 3, cg_opd_reg(A64_X0, 8), cg_opd_mem(A64_X1, CG_REG_NONE, 1, 4, 4), cg_opd_imm(1, 4));
	add_inst(fx.block, A64_LDR, 3, cg_opd_reg(A64_X0, 8), cg_opd_mem(A64_X1, CG_REG_NONE, 1, -4, 4), cg_opd_imm(1, 4));

	/* Stores. */
	add_access(fx.block, A64_STR, A64_X0, 4, A64_X1, 0, 1);
	add_access(fx.block, A64_STR, A64_X0, 4, A64_X1, 2, 2);
	add_access(fx.block, A64_STR, A64_X0, 4, A64_X1, 4, 4);
	add_access(fx.block, A64_STR, A64_X0, 8, A64_SP, 16, 8);
	add_access(fx.block, A64_STR, A64_X0, 8, A64_SP, -32, 8);
	add_access(fx.block, A64_STR, A64_X2, 4, A64_SP, -1, 1);
	add_access(fx.block, A64_STR, A64_X2, 4, A64_SP, 1, 2);
	add_access(fx.block, A64_STR, A64_XZR, 8, A64_X1, 0, 8);
	add_access(fx.block, A64_STR, A64_XZR, 4, A64_X1, 4, 4);

	/* V registers: s, d and q by the access size. */
	add_access(fx.block, A64_LDR_FP, A64_V0, 4, A64_X1, 4, 4);
	add_access(fx.block, A64_LDR_FP, A64_V0, 8, A64_X1, 8, 8);
	add_access(fx.block, A64_LDR_FP, A64_V0, 16, A64_X1, 16, 16);
	add_access(fx.block, A64_LDR_FP, A64_V0, 16, A64_X1, 65520, 16);
	add_access(fx.block, A64_STR_FP, A64_V1, 16, A64_X1, 0, 16);
	add_access(fx.block, A64_LDR_FP, A64_V0, 8, A64_X1, -8, 8);
	add_access(fx.block, A64_STR_FP, A64_V8, 8, A64_X29, 16, 8);

	/* A register offset, shifted by the log of the scale. */
	add2(fx.block, A64_LDR, cg_opd_reg(A64_X0, 8), cg_opd_mem(A64_X1, A64_X2, 1, 0, 8));
	add2(fx.block, A64_LDR, cg_opd_reg(A64_X0, 8), cg_opd_mem(A64_X1, A64_X2, 8, 0, 8));
	add2(fx.block, A64_LDR, cg_opd_reg(A64_X0, 4), cg_opd_mem(A64_X1, A64_X2, 4, 0, 4));
	add2(fx.block, A64_LDR, cg_opd_reg(A64_X0, 4), cg_opd_mem(A64_X1, A64_X2, 1, 0, 1));
	add2(fx.block, A64_STR_FP, cg_opd_reg(A64_V0, 8), cg_opd_mem(A64_X1, A64_X2, 8, 0, 8));

	/* Pairs. */
	add3(fx.block, A64_LDP, cg_opd_reg(A64_X29, 8), cg_opd_reg(A64_X30, 8), cg_opd_mem(A64_SP, CG_REG_NONE, 1, 0, 8));
	add3(fx.block, A64_STP, cg_opd_reg(A64_X29, 8), cg_opd_reg(A64_X30, 8), cg_opd_mem(A64_SP, CG_REG_NONE, 1, 16, 8));
	add3(fx.block, A64_STP, cg_opd_reg(A64_X19, 8), cg_opd_reg(A64_X20, 8), cg_opd_mem(A64_X29, CG_REG_NONE, 1, -16, 8));
	add_return(fx.block);
	expect_text("memory", &fx, expected);
	fixture_close(&fx);
}

/* Checks a64 emit adrp lo12 got: the address of a symbol through adrp and a low-twelve-bit add, or through the GOT. */
static void
test_a64_emit_adrp_lo12_got(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tadrp\tx0, g",
		"\tadd\tx0, x0, :lo12:g",
		"\tadrp\tx1, g+8",
		"\tadd\tx1, x1, :lo12:g+8",
		"\tadrp\tx2, g-4",
		"\tadd\tx2, x2, :lo12:g-4",
		"\tadrp\tx3, :got:g",
		"\tldr\tx3, [x3, :got_lo12:g]",
		"\tadrp\tx4, g-1",
		"\tadd\tx5, x6, :lo12:g-1",
		"\tldr\tx7, [x8, :got_lo12:g]",
		"\tbl\tg",
		"\tret",
		NULL
	};
	struct fixture fx;
	uint32_t symbol;

	/* The operand's symbol number is the module index plus one. */
	fixture_open(&fx);
	symbol = fx.data_symbol + 1;
	add2(fx.block, A64_ADRP, cg_opd_reg(A64_X0, 8), cg_opd_sym(symbol, 0, CG_REF_PCREL));
	add3(fx.block, A64_ADD_LO12, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X0, 8), cg_opd_sym(symbol, 0, CG_REF_PCREL));
	add2(fx.block, A64_ADRP, cg_opd_reg(A64_X1, 8), cg_opd_sym(symbol, 8, CG_REF_PCREL));
	add3(fx.block, A64_ADD_LO12, cg_opd_reg(A64_X1, 8), cg_opd_reg(A64_X1, 8), cg_opd_sym(symbol, 8, CG_REF_PCREL));
	add2(fx.block, A64_ADRP, cg_opd_reg(A64_X2, 8), cg_opd_sym(symbol, -4, CG_REF_PCREL));
	add3(fx.block, A64_ADD_LO12, cg_opd_reg(A64_X2, 8), cg_opd_reg(A64_X2, 8), cg_opd_sym(symbol, -4, CG_REF_PCREL));
	add2(fx.block, A64_ADRP, cg_opd_reg(A64_X3, 8), cg_opd_sym(symbol, 0, CG_REF_GOT));
	add3(fx.block, A64_LDR_GOT, cg_opd_reg(A64_X3, 8), cg_opd_reg(A64_X3, 8), cg_opd_sym(symbol, 0, CG_REF_GOT));
	add2(fx.block, A64_ADRP, cg_opd_reg(A64_X4, 8), cg_opd_sym(symbol, -1, CG_REF_PCREL));
	add3(fx.block, A64_ADD_LO12, cg_opd_reg(A64_X5, 8), cg_opd_reg(A64_X6, 8), cg_opd_sym(symbol, -1, CG_REF_PCREL));
	add3(fx.block, A64_LDR_GOT, cg_opd_reg(A64_X7, 8), cg_opd_reg(A64_X8, 8), cg_opd_sym(symbol, 0, CG_REF_GOT));
	add2(fx.block, A64_BL, cg_opd_sym(symbol, 0, CG_REF_CALL), cg_opd_imm(0, 8));
	add_return(fx.block);
	expect_text("symbols", &fx, expected);
	fixture_close(&fx);
}

/* Checks a64 emit cmn for negative compare: a compare with a negative immediate is a cmn of its magnitude. */
static void
test_a64_emit_cmn_for_negative_compare(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tcmp\tx0, x1",
		"\tcmp\tw1, #5",
		"\tcmp\tx0, #0",
		"\tcmn\tx0, #1",
		"\tcmn\tw1, #4095",
		"\tcmn\tx2, #4096",
		"\tcmp\tw3, #4095",
		"\tcmp\tx4, #4096",
		"\tcset\tw0, ne",
		"\tret",
		NULL
	};
	struct fixture fx;

	/* Only a negative immediate changes the mnemonic. */
	fixture_open(&fx);
	add2(fx.block, A64_CMP, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8));
	add2(fx.block, A64_CMP, cg_opd_reg(A64_X1, 4), cg_opd_imm(5, 4));
	add2(fx.block, A64_CMP, cg_opd_reg(A64_X0, 8), cg_opd_imm(0, 8));
	add2(fx.block, A64_CMP, cg_opd_reg(A64_X0, 8), cg_opd_imm(-1, 8));
	add2(fx.block, A64_CMP, cg_opd_reg(A64_X1, 4), cg_opd_imm(-4095, 4));
	add2(fx.block, A64_CMP, cg_opd_reg(A64_X2, 8), cg_opd_imm(-4096, 8));
	add2(fx.block, A64_CMP, cg_opd_reg(A64_X3, 4), cg_opd_imm(4095, 4));
	add2(fx.block, A64_CMP, cg_opd_reg(A64_X4, 8), cg_opd_imm(4096, 8));
	add2(fx.block, A64_CSET, cg_opd_reg(A64_X0, 4), cg_opd_imm(A64_CC_NE, 4));
	add_return(fx.block);
	expect_text("compare", &fx, expected);
	fixture_close(&fx);
}

/* Checks a64 emit jump table: the table jump, its table and the entries it consumes. */
static void
test_a64_emit_jump_table(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tadr\tx15, .L@F.j0",
		"\tldrsw\tx9, [x15, x9, lsl #2]",
		"\tadd\tx15, x15, x9",
		"\tbr\tx15",
		".L@F.j0:",
		"\t.word\t.L@F.1-.L@F.j0",
		"\t.word\t.L@F.2-.L@F.j0",
		"\t.word\t.L@F.1-.L@F.j0",
		".L@F.1:",
		"\tret",
		".L@F.2:",
		"\tadr\tx15, .L@F.j7",
		"\tldrsw\tx10, [x15, x10, lsl #2]",
		"\tadd\tx15, x15, x10",
		"\tbr\tx15",
		".L@F.j7:",
		"\t.word\t.L@F.0-.L@F.j7",
		".L@F.3:",
		"\tret",
		NULL
	};
	struct fixture fx;
	struct cg_block *second;
	struct cg_block *third;
	struct cg_block *fourth;

	/* A table of three entries in block 0, and one of a single entry, numbered 7, in block 2; the entries belong to the jump, not to the blocks' own lines. */
	fixture_open(&fx);
	second = cg_block_new(&fx.func);
	third = cg_block_new(&fx.func);
	fourth = cg_block_new(&fx.func);
	add2(fx.block, A64_JMP_TABLE, cg_opd_reg(A64_X9, 8), cg_opd_imm(0, 4));
	add_inst(fx.block, A64_JT_TARGET, 1, cg_opd_block(1), cg_opd_none(), cg_opd_none());
	add_inst(fx.block, A64_JT_TARGET, 1, cg_opd_block(2), cg_opd_none(), cg_opd_none());
	add_inst(fx.block, A64_JT_TARGET, 1, cg_opd_block(1), cg_opd_none(), cg_opd_none());
	add_return(second);
	add2(third, A64_JMP_TABLE, cg_opd_reg(A64_X10, 8), cg_opd_imm(7, 4));
	add_inst(third, A64_JT_TARGET, 1, cg_opd_block(0), cg_opd_none(), cg_opd_none());
	add_return(fourth);
	expect_text("tables", &fx, expected);
	fixture_close(&fx);
}

/*
 * Builds a function of padding words and conditional branches.
 *
 * Block 0 holds the padding moves, a conditional branch and a compare-and-branch to block 1, and a jump to block 2 that skips block 1; blocks 1 and 2 return.
 */
static void
build_branchy_function(
	struct fixture *fx,
	unsigned padding)
{
	unsigned number;

	/* One word each: a plain move. */
	for (number = 0;
	     number < padding;
	     number++)
		add2(fx->block, A64_MOV, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8));

	/* The branches: two words each in the far form, and a jump that skips the next block. */
	add2(fx->block, A64_BCOND, cg_opd_imm(A64_CC_EQ, 4), cg_opd_block(1));
	add2(fx->block, A64_CBNZ, cg_opd_reg(A64_X0, 4), cg_opd_block(1));
	add_inst(fx->block, A64_B, 1, cg_opd_block(2), cg_opd_none(), cg_opd_none());
	add_return(cg_block_new(&fx->func));
	add_return(cg_block_new(&fx->func));
}

/*
 * Builds a function whose first block is padding words and a three-entry table jump, followed by a block with a conditional branch and a jump over a return, and a last return.
 */
static void
build_table_function(
	struct fixture *fx,
	unsigned padding)
{
	struct cg_block *second;
	unsigned number;

	/* The padding, then the table jump with its three entries, all to block 1. */
	for (number = 0;
	     number < padding;
	     number++)
		add2(fx->block, A64_MOV, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8));

	second = cg_block_new(&fx->func);
	add2(fx->block, A64_JMP_TABLE, cg_opd_reg(A64_X9, 8), cg_opd_imm(0, 4));
	for (number = 0;
	     number < 3;
	     number++)
		add_inst(fx->block, A64_JT_TARGET, 1, cg_opd_block(1), cg_opd_none(), cg_opd_none());

	/* Block 1 branches to block 2 on equal and jumps over it to block 3. */
	add2(second, A64_BCOND, cg_opd_imm(A64_CC_EQ, 4), cg_opd_block(2));
	add_inst(second, A64_B, 1, cg_opd_block(3), cg_opd_none(), cg_opd_none());
	add_return(cg_block_new(&fx->func));
	add_return(cg_block_new(&fx->func));
}

/* Tells whether a text ends with a given tail (a NUL-terminated string). */
static int
text_ends_with(
	const struct zc_buf *text,
	const char *tail)
{
	size_t length;

	/* A tail longer than the text is not at its end. */
	length = strlen(tail);
	if (text->length < length)
		return 0;

	if (memcmp((const char *)text->data + text->length - length, tail, length) != 0)
		return 0;

	/* Succeeded: the text ends with the tail. */
	return 1;
}

/* Writes the function that build_branchy_function or build_table_function makes, and checks that its text ends with the expected lines. */
static void
expect_tail(
	const char *name,
	int with_table,
	unsigned padding,
	const char *const *tail_lines)
{
	struct fixture fx;
	struct zc_buf text;
	struct zc_buf tail;
	int ends;

	/* Builds and writes the function. */
	fixture_open(&fx);
	if (with_table)
		build_table_function(&fx, padding);
	else
		build_branchy_function(&fx, padding);

	zc_buf_init(&text);
	a64_emit_body(&fx.func, &fx.module, &text);

	/* The tail is at the very end of the text. */
	zc_buf_init(&tail);
	expand_lines(&tail, tail_lines, fx.function_symbol);
	ends = text_ends_with(&text, (const char *)tail.data);
	if (!ends)
		printf("  in case %s\n", name);

	CHECK(ends);
	zc_buf_free(&tail);
	zc_buf_free(&text);
	fixture_close(&fx);
}

/* Checks a64 emit far branches: up to 245760 words the conditional branches are plain, beyond it they are an inverted branch around a jump. */
static void
test_a64_emit_far_branches(void)
{
	static const char *const near_tail[] = {
		"\tb.eq\t.L@F.1",
		"\tcbnz\tw0, .L@F.1",
		"\tb\t.L@F.2",
		".L@F.1:",
		"\tret",
		".L@F.2:",
		"\tret",
		NULL
	};
	static const char *const far_tail[] = {
		"\tb.ne\t.L@F.c0",
		"\tb\t.L@F.1",
		".L@F.c0:",
		"\tcbz\tw0, .L@F.c1",
		"\tb\t.L@F.1",
		".L@F.c1:",
		"\tb\t.L@F.2",
		".L@F.1:",
		"\tret",
		".L@F.2:",
		"\tret",
		NULL
	};
	/* The branch to the next block and the jump over it become the opposite branch to block 3. */
	static const char *const table_near_tail[] = {
		"\tb.ne\t.L@F.3",
		".L@F.2:",
		"\tret",
		".L@F.3:",
		"\tret",
		NULL
	};
	static const char *const table_far_tail[] = {
		"\tb.eq\t.L@F.c0",
		"\tb\t.L@F.3",
		".L@F.c0:",
		".L@F.2:",
		"\tret",
		".L@F.3:",
		"\tret",
		NULL
	};

	/* The words: padding, the two branches (two words each in the far form), the jump, and two returns, so 245753 of padding make exactly 245760 words. */
	expect_tail("branchy at the limit", 0, 245753, near_tail);

	/* One more word and the function is large: both conditional branches are written in the far form, numbered in order. */
	expect_tail("branchy past the limit", 0, 245754, far_tail);

	/* A table jump counts four words and each entry one: with the branch (two words), the jump, and two returns the padding that reaches the limit is 245748. */
	expect_tail("table at the limit", 1, 245748, table_near_tail);
	expect_tail("table past the limit", 1, 245749, table_far_tail);
}

/* Checks a64 emit jumps that are not to a block: a jump whose operand is a symbol is kept even when the number of the symbol is the number of the next block. */
static void
test_a64_emit_jump_to_symbol(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tb\tmemcpy",
		".L@F.1:",
		"\tret",
		NULL
	};
	struct fixture fx;
	struct cg_block *second;

	/* Block 0 ends with a jump to the first symbol of the module, memcpy, whose number plus one is the number of block 1. */
	fixture_open(&fx);
	second = cg_block_new(&fx.func);
	add_inst(fx.block, A64_B, 1, cg_opd_sym(1, 0, CG_REF_CALL), cg_opd_none(), cg_opd_none());
	add_return(second);
	expect_text("jump to a symbol", &fx, expected);
	fixture_close(&fx);
}

/* Checks a64 emit block labels: every block has a label, block 0 included, a jump to the next block is left out and other jumps and branches name their targets. */
static void
test_a64_emit_block_labels(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tb.eq\t.L@F.2",
		".L@F.1:",
		"\tcbnz\tx9, .L@F.1",
		"\tb\t.L@F.0",
		".L@F.2:",
		"\tbl\tg",
		"\tblr\tx9",
		"\tret",
		NULL
	};
	static const char *const conditions[] = {
		".L@F.0:",
		"\tb.eq\t.L@F.0",
		"\tb.ne\t.L@F.0",
		"\tb.hs\t.L@F.0",
		"\tb.lo\t.L@F.0",
		"\tb.mi\t.L@F.0",
		"\tb.pl\t.L@F.0",
		"\tb.vs\t.L@F.0",
		"\tb.vc\t.L@F.0",
		"\tb.hi\t.L@F.0",
		"\tb.ls\t.L@F.0",
		"\tb.ge\t.L@F.0",
		"\tb.lt\t.L@F.0",
		"\tb.gt\t.L@F.0",
		"\tb.le\t.L@F.0",
		"\tb.al\t.L@F.0",
		"\tcset\tw0, eq",
		"\tcset\tw0, ne",
		"\tcset\tw0, hs",
		"\tcset\tw0, lo",
		"\tcset\tw0, mi",
		"\tcset\tw0, pl",
		"\tcset\tw0, vs",
		"\tcset\tw0, vc",
		"\tcset\tw0, hi",
		"\tcset\tw0, ls",
		"\tcset\tw0, ge",
		"\tcset\tw0, lt",
		"\tcset\tw0, gt",
		"\tcset\tw0, le",
		"\tcset\tw0, al",
		NULL
	};
	struct fixture fx;
	struct cg_block *second;
	struct cg_block *third;
	unsigned number;

	/* A branch in block 0 and a jump to block 1, which follows and so is left out; block 1 loops to itself with a compare-and-branch and jumps back to block 0; block 2 calls and returns. */
	fixture_open(&fx);
	second = cg_block_new(&fx.func);
	third = cg_block_new(&fx.func);
	add2(fx.block, A64_BCOND, cg_opd_imm(A64_CC_EQ, 4), cg_opd_block(2));
	add_inst(fx.block, A64_B, 1, cg_opd_block(1), cg_opd_none(), cg_opd_none());
	add2(second, A64_CBNZ, cg_opd_reg(A64_X9, 8), cg_opd_block(1));
	add_inst(second, A64_B, 1, cg_opd_block(0), cg_opd_none(), cg_opd_none());
	add2(third, A64_BL, cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_CALL), cg_opd_imm(0, 8));
	add2(third, A64_BL, cg_opd_reg(A64_X9, 8), cg_opd_imm(0, 8));
	add_return(third);
	expect_text("labels", &fx, expected);
	fixture_close(&fx);

	/* All fifteen conditions, in the branch and in the set, are named as the architecture names them. */
	fixture_open(&fx);
	for (number = 0;
	     number < 15;
	     number++)
		add2(fx.block, A64_BCOND, cg_opd_imm((int64_t)number, 4), cg_opd_block(0));

	for (number = 0;
	     number < 15;
	     number++)
		add2(fx.block, A64_CSET, cg_opd_reg(A64_X0, 4), cg_opd_imm((int64_t)number, 4));

	expect_text("conditions", &fx, conditions);
	fixture_close(&fx);
}

/* Checks the text of the remaining instructions: arithmetic, the V register forms and conversions. */
static void
test_a64_emit_opcodes_text(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tand\tx0, x1, #255",
		"\torr\tw0, w1, w2",
		"\teor\tx0, x1, #-16",
		"\tlsl\tx0, x1, #3",
		"\tlsr\tw0, w1, w2",
		"\tasr\tx0, x1, #63",
		"\tmvn\tx0, x1",
		"\tneg\tw0, w1",
		"\tmul\tx0, x1, x2",
		"\tsdiv\tw0, w1, w2",
		"\tudiv\tx0, x1, x2",
		"\trev16\tw0, w1",
		"\trev\tx0, x1",
		"\tsub\tsp, sp, x9",
		"\tmov\tx0, sp",
		"\tmov\tsp, x1",
		"\tfmov\tx0, d1",
		"\tfmov\tw0, s1",
		"\tfmov\td0, x1",
		"\tfmov\ts0, w1",
		"\tfmov\td0, xzr",
		"\tfmov\ts0, wzr",
		"\tfadd\td0, d1, d2",
		"\tfsub\ts0, s1, s2",
		"\tfmul\td3, d4, d5",
		"\tfdiv\ts3, s4, s5",
		"\tfneg\td0, d1",
		"\tfcmp\td0, d1",
		"\tfcmp\ts2, s3",
		"\tscvtf\td0, x1",
		"\tscvtf\ts0, w1",
		"\tucvtf\td0, x1",
		"\tfcvtzs\tx0, d1",
		"\tfcvtzs\tw0, s1",
		"\tfcvtzu\tx0, d1",
		"\tfcvt\td0, s1",
		"\tfcvt\ts0, d1",
		"\tret",
		NULL
	};
	struct fixture fx;

	/* Logical and shift forms with an immediate or a register as the last operand. */
	fixture_open(&fx);
	add3(fx.block, A64_AND, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_imm(255, 8));
	add3(fx.block, A64_ORR, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_X1, 4), cg_opd_reg(A64_X2, 4));
	add3(fx.block, A64_EOR, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_imm(-16, 8));
	add3(fx.block, A64_LSL, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_imm(3, 8));
	add3(fx.block, A64_LSR, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_X1, 4), cg_opd_reg(A64_X2, 4));
	add3(fx.block, A64_ASR, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_imm(63, 8));
	add2(fx.block, A64_MVN, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8));
	add2(fx.block, A64_NEG, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_X1, 4));
	add3(fx.block, A64_MUL, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_reg(A64_X2, 8));
	add3(fx.block, A64_SDIV, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_X1, 4), cg_opd_reg(A64_X2, 4));
	add3(fx.block, A64_UDIV, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_reg(A64_X2, 8));
	add2(fx.block, A64_REV16, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_X1, 4));
	add2(fx.block, A64_REV, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8));

	/* Stack pointer forms. */
	add_inst(fx.block, A64_SUB_SP, 1, cg_opd_reg(A64_X9, 8), cg_opd_none(), cg_opd_none());
	add_inst(fx.block, A64_MOV_FROM_SP, 1, cg_opd_reg(A64_X0, 8), cg_opd_none(), cg_opd_none());
	add_inst(fx.block, A64_MOV_TO_SP, 1, cg_opd_reg(A64_X1, 8), cg_opd_none(), cg_opd_none());

	/* Moves between the register files, and the zero forms. */
	add2(fx.block, A64_FMOV_TO_GPR, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_V1, 8));
	add2(fx.block, A64_FMOV_TO_GPR, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_V1, 4));
	add2(fx.block, A64_FMOV_FROM_GPR, cg_opd_reg(A64_V0, 8), cg_opd_reg(A64_X1, 8));
	add2(fx.block, A64_FMOV_FROM_GPR, cg_opd_reg(A64_V0, 4), cg_opd_reg(A64_X1, 4));
	add_inst(fx.block, A64_FMOV_ZERO, 1, cg_opd_reg(A64_V0, 8), cg_opd_none(), cg_opd_none());
	add_inst(fx.block, A64_FMOV_ZERO, 1, cg_opd_reg(A64_V0, 4), cg_opd_none(), cg_opd_none());

	/* Floating arithmetic and comparison. */
	add3(fx.block, A64_FADD, cg_opd_reg(A64_V0, 8), cg_opd_reg(A64_V1, 8), cg_opd_reg(A64_V2, 8));
	add3(fx.block, A64_FSUB, cg_opd_reg(A64_V0, 4), cg_opd_reg(A64_V1, 4), cg_opd_reg(A64_V2, 4));
	add3(fx.block, A64_FMUL, cg_opd_reg(A64_V3, 8), cg_opd_reg(A64_V4, 8), cg_opd_reg(A64_V5, 8));
	add3(fx.block, A64_FDIV, cg_opd_reg(A64_V3, 4), cg_opd_reg(A64_V4, 4), cg_opd_reg(A64_V5, 4));
	add2(fx.block, A64_FNEG, cg_opd_reg(A64_V0, 8), cg_opd_reg(A64_V1, 8));
	add2(fx.block, A64_FCMP, cg_opd_reg(A64_V0, 8), cg_opd_reg(A64_V1, 8));
	add2(fx.block, A64_FCMP, cg_opd_reg(A64_V2, 4), cg_opd_reg(A64_V3, 4));

	/* Conversions between the integer and floating registers, and between the floating sizes. */
	add2(fx.block, A64_SCVTF, cg_opd_reg(A64_V0, 8), cg_opd_reg(A64_X1, 8));
	add2(fx.block, A64_SCVTF, cg_opd_reg(A64_V0, 4), cg_opd_reg(A64_X1, 4));
	add2(fx.block, A64_UCVTF, cg_opd_reg(A64_V0, 8), cg_opd_reg(A64_X1, 8));
	add2(fx.block, A64_FCVTZS, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_V1, 8));
	add2(fx.block, A64_FCVTZS, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_V1, 4));
	add2(fx.block, A64_FCVTZU, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_V1, 8));
	add2(fx.block, A64_FCVT, cg_opd_reg(A64_V0, 8), cg_opd_reg(A64_V1, 4));
	add2(fx.block, A64_FCVT, cg_opd_reg(A64_V0, 4), cg_opd_reg(A64_V1, 8));
	add_return(fx.block);
	expect_text("opcodes", &fx, expected);
	fixture_close(&fx);
}

/* Checks the simple forms of the later language standards: acquire loads and release stores, barriers, the thread pointer and the thread-local addresses. */
static void
test_a64_emit_simple_forms(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tldar\tx0, [x1]",
		"\tldar\tw0, [x1]",
		"\tldarb\tw0, [x1]",
		"\tldarh\tw0, [x1]",
		"\tstlr\tx0, [x1]",
		"\tstlr\tw0, [x1]",
		"\tstlrb\tw0, [x1]",
		"\tstlrh\tw0, [x1]",
		"\tdmb\tish",
		"\tdmb\tishld",
		"\tdmb\tishst",
		"\tmrs\tx0, tpidr_el0",
		"\tadd\tx0, x1, #:tprel_hi12:g, lsl #12",
		"\tadd\tx0, x0, #:tprel_lo12_nc:g",
		"\tadrp\tx2, :gottprel:g",
		"\tldr\tx2, [x2, #:gottprel_lo12:g]",
		"\tadd\tx0, x1, #:tprel_hi12:g+8, lsl #12",
		"\tadd\tx0, x0, #:tprel_lo12_nc:g+8",
		"\tret",
		NULL
	};
	struct fixture fx;
	uint32_t symbol;

	/* An acquire load and a release store are named by the access size and take no displacement. */
	fixture_open(&fx);
	symbol = fx.data_symbol + 1;
	add_access(fx.block, A64_LDAR, A64_X0, 8, A64_X1, 0, 8);
	add_access(fx.block, A64_LDAR, A64_X0, 4, A64_X1, 0, 4);
	add_access(fx.block, A64_LDAR, A64_X0, 4, A64_X1, 0, 1);
	add_access(fx.block, A64_LDAR, A64_X0, 4, A64_X1, 0, 2);
	add_access(fx.block, A64_STLR, A64_X0, 8, A64_X1, 0, 8);
	add_access(fx.block, A64_STLR, A64_X0, 4, A64_X1, 0, 4);
	add_access(fx.block, A64_STLR, A64_X0, 4, A64_X1, 0, 1);
	add_access(fx.block, A64_STLR, A64_X0, 4, A64_X1, 0, 2);

	/* The barrier options 0, 1 and 2 are the full, load and store barriers of the inner shareable domain. */
	add_inst(fx.block, A64_DMB, 1, cg_opd_imm(0, 4), cg_opd_none(), cg_opd_none());
	add_inst(fx.block, A64_DMB, 1, cg_opd_imm(1, 4), cg_opd_none(), cg_opd_none());
	add_inst(fx.block, A64_DMB, 1, cg_opd_imm(2, 4), cg_opd_none(), cg_opd_none());

	/* The thread pointer and the two ways to a thread-local address with a fixed offset. */
	add_inst(fx.block, A64_MRS_TP, 1, cg_opd_reg(A64_X0, 8), cg_opd_none(), cg_opd_none());
	add3(fx.block, A64_TLS_LE, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_sym(symbol, 0, CG_REF_TLS_LE));
	add2(fx.block, A64_TLS_IE, cg_opd_reg(A64_X2, 8), cg_opd_sym(symbol, 0, CG_REF_TLS_IE));
	add3(fx.block, A64_TLS_LE, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_sym(symbol, 8, CG_REF_TLS_LE));
	add_return(fx.block);
	expect_text("simple forms", &fx, expected);
	fixture_close(&fx);
}

/*
 * Checks a64 emit c17 forms: the loop expansions of the atomic operations and the general-dynamic sequence.
 *
 * The expected text is written from the instruction definitions: LDAXR and STLXR with the B and H forms for one and
 * two bytes and w registers up to four, the status in w15, and numeric labels the loops reuse.  The general-dynamic
 * sequence is the four instructions the linker recognises.
 *
 * Values referenced: [ARMARM] LDAXR, LDAXRB, LDAXRH, STLXR, STLXRB, STLXRH, CBNZ, CLREX; [AAELF64] 2026Q3,
 * "Thread-Local Storage" (the general-dynamic sequence).
 */
static void
test_a64_emit_c17_forms(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"1:",
		"\tldaxr\tx12, [x9]",
		"\tadd\tx13, x12, x10",
		"\tstlxr\tw15, x13, [x9]",
		"\tcbnz\tw15, 1b",
		"1:",
		"\tldaxr\tw12, [x9]",
		"\tsub\tw13, w12, w10",
		"\tstlxr\tw15, w13, [x9]",
		"\tcbnz\tw15, 1b",
		"1:",
		"\tldaxrb\tw12, [x9]",
		"\tand\tw13, w12, w10",
		"\tstlxrb\tw15, w13, [x9]",
		"\tcbnz\tw15, 1b",
		"1:",
		"\tldaxrh\tw12, [x9]",
		"\torr\tw13, w12, w10",
		"\tstlxrh\tw15, w13, [x9]",
		"\tcbnz\tw15, 1b",
		"1:",
		"\tldaxr\tw12, [x9]",
		"\teor\tw13, w12, w10",
		"\tstlxr\tw15, w13, [x9]",
		"\tcbnz\tw15, 1b",
		"1:",
		"\tldaxr\tx12, [x9]",
		"\tmov\tx13, x10",
		"\tstlxr\tw15, x13, [x9]",
		"\tcbnz\tw15, 1b",
		"1:",
		"\tldaxr\tx12, [x9]",
		"\tcmp\tx12, x10",
		"\tb.ne\t2f",
		"\tstlxr\tw15, x11, [x9]",
		"\tcbnz\tw15, 1b",
		"\tb\t3f",
		"2:",
		"\tclrex",
		"3:",
		"1:",
		"\tldaxr\tw12, [x9]",
		"\tcmp\tw12, w10",
		"\tb.ne\t2f",
		"\tstlxr\tw15, w11, [x9]",
		"\tcbnz\tw15, 1b",
		"\tb\t3f",
		"2:",
		"\tclrex",
		"3:",
		"1:",
		"\tldaxrb\tw12, [x9]",
		"\tcmp\tw12, w10",
		"\tb.ne\t2f",
		"\tstlxrb\tw15, w11, [x9]",
		"\tcbnz\tw15, 1b",
		"\tb\t3f",
		"2:",
		"\tclrex",
		"3:",
		"1:",
		"\tldaxrh\tw12, [x9]",
		"\tcmp\tw12, w10",
		"\tb.ne\t2f",
		"\tstlxrh\tw15, w11, [x9]",
		"\tcbnz\tw15, 1b",
		"\tb\t3f",
		"2:",
		"\tclrex",
		"3:",
		"\tadrp\tx0, :tlsgd:g",
		"\tadd\tx0, x0, :tlsgd_lo12:g",
		"\tbl\t__tls_get_addr",
		"\tnop",
		"\tret",
		NULL
	};
	static const struct {
		int64_t operation;
		unsigned size;
	} loops[] = {
		{ IR_RMW_ADD, 8 }, { IR_RMW_SUB, 4 }, { IR_RMW_AND, 1 }, { IR_RMW_OR, 2 }, { IR_RMW_XOR, 4 }, { IR_RMW_XCHG, 8 }
	};
	static const unsigned exchange_sizes[4] = { 8, 4, 1, 2 };
	struct fixture fx;
	unsigned number;

	/* The six operations, with the access widths that choose the register names and the B and H forms. */
	fixture_open(&fx);
	for (number = 0; number < ZC_COUNTOF(loops); number++)
		add_inst(fx.block, A64_ATOMIC_RMW_LOOP, 1, cg_opd_imm(loops[number].operation, loops[number].size), cg_opd_none(), cg_opd_none());

	/* The exchange of eight, four, one and two bytes. */
	for (number = 0; number < 4; number++)
		add_inst(fx.block, A64_CMPXCHG_LOOP, 1, cg_opd_imm(0, exchange_sizes[number]), cg_opd_none(), cg_opd_none());

	/* The general-dynamic sequence of the object g. */
	add_inst(fx.block, A64_TLS_GD, 1, cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_TLS_GD), cg_opd_none(), cg_opd_none());
	add_return(fx.block);
	expect_text("c17 forms", &fx, expected);
	fixture_close(&fx);
}

/* Checks the text of an inline assembly statement: what the operands, the modifiers and the escapes become, and the end of the line. */
static void
test_a64_emit_asm(void)
{
	static const struct cg_asm_operand operands[] = {
		{ CG_ASM_REG, A64_X9, 8, 0 },
		{ CG_ASM_REG, A64_X10, 4, 0 },
		{ CG_ASM_MEM, A64_X11, 8, 0 },
		{ CG_ASM_IMM, CG_REG_NONE, 0, -40 },
		{ CG_ASM_REG, A64_V16, 8, 0 },
		{ CG_ASM_REG, A64_V17, 4, 0 }
	};
	struct text_case {
		const char *name;
		const char *text;
		int is_basic;
		const char *expected;
	};
	static const struct text_case cases[] = {
		{ "general register of eight bytes", "mov %0, %0", 0, "\tmov x9, x9" },
		{ "general register of four bytes", "mov %1, %1", 0, "\tmov x10, x10" },
		{ "modifier w", "add %w0, %w1, #1", 0, "\tadd w9, w10, #1" },
		{ "modifier x", "add %x1, %x1, #1", 0, "\tadd x10, x10, #1" },
		{ "memory", "ldr x0, %2", 0, "\tldr x0, [x11]" },
		{ "constant", "add x0, x0, #%3", 0, "\tadd x0, x0, #-40" },
		{ "constant without hash", "add x0, x0, %3", 0, "\tadd x0, x0, -40" },
		{ "modified constant", "add x0, x0, %c3", 0, "\tadd x0, x0, -40" },
		{ "vector of eight bytes", "fmov %4, %4", 0, "\tfmov d16, d16" },
		{ "vector of four bytes", "fmov %5, %5", 0, "\tfmov s17, s17" },
		{ "modifier b", "x %b4", 0, "\tx b16" },
		{ "modifier h", "x %h4", 0, "\tx h16" },
		{ "modifier s", "x %s4", 0, "\tx s16" },
		{ "modifier d", "x %d5", 0, "\tx d17" },
		{ "modifier q", "x %q4", 0, "\tx q16" },
		{ "percent", "mrs x0, 100%%", 0, "\tmrs x0, 100%" },
		{ "newline ends", "mov %0, %0\n", 0, "\tmov x9, x9" },
		{ "two lines", "mov %0, %0\nmov %1, %1", 0, "\tmov x9, x9\nmov x10, x10" },
		{ "semicolon", "mov %0, %0; mov %1, %1", 0, "\tmov x9, x9; mov x10, x10" },
		{ "basic", "isb", 1, "\tisb" },
		{ "basic percent", "mov x0, 100%%", 1, "\tmov x0, 100%%" },
		{ "empty", "", 0, NULL }
	};
	static const char *const header_and_return[] = { ".L@F.0:", "\tret", NULL };
	struct cg_asm description;
	struct fixture fx;
	struct cg_inst *inst;
	const char *lines[4];
	unsigned count;
	unsigned number;

	count = (unsigned)(sizeof(cases) / sizeof(cases[0]));
	for (number = 0;
	     number < count;
	     number++) {
		memset(&description, 0, sizeof(description));
		description.text = cases[number].text;
		description.is_basic = cases[number].is_basic;
		description.operand_count = (unsigned)(sizeof(operands) / sizeof(operands[0]));
		description.operands = operands;

		fixture_open(&fx);
		inst = cg_append(fx.block, A64_ASM, 0, NULL);
		inst->inline_asm = &description;
		add_return(fx.block);

		/* An empty text writes nothing at all. */
		if (cases[number].expected == NULL) {
			expect_text(cases[number].name, &fx, header_and_return);
		} else {
			lines[0] = ".L@F.0:";
			lines[1] = cases[number].expected;
			lines[2] = "\tret";
			lines[3] = NULL;
			expect_text(cases[number].name, &fx, lines);
		}

		fixture_close(&fx);
	}
}

/* Builds a function of padding moves and one inline assembly statement, followed by the branches of build_branchy_function. */
static void
build_asm_function(
	struct fixture *fx,
	struct cg_asm *description,
	unsigned padding)
{
	struct cg_inst *inst;

	/* The statement, then the padding and the branches. */
	inst = cg_append(fx->block, A64_ASM, 0, NULL);
	inst->inline_asm = description;
	build_branchy_function(fx, padding);
}

/* Checks the words an inline assembly statement counts for in the size of a function: none for an empty text, eight for each line. */
static void
test_a64_emit_asm_words(void)
{
	static const char *const near_tail[] = {
		"\tb.eq\t.L@F.1",
		"\tcbnz\tw0, .L@F.1",
		"\tb\t.L@F.2",
		".L@F.1:",
		"\tret",
		".L@F.2:",
		"\tret",
		NULL
	};
	static const char *const far_tail[] = {
		"\tb.ne\t.L@F.c0",
		"\tb\t.L@F.1",
		".L@F.c0:",
		"\tcbz\tw0, .L@F.c1",
		"\tb\t.L@F.1",
		".L@F.c1:",
		"\tb\t.L@F.2",
		".L@F.1:",
		"\tret",
		".L@F.2:",
		"\tret",
		NULL
	};
	static const struct cg_asm_operand no_operands[1] = { { CG_ASM_IMM, CG_REG_NONE, 0, 0 } };
	struct word_case {
		const char *name;
		const char *text;
		unsigned words;
	};
	static const struct word_case cases[] = {
		{ "empty", "", 0 },
		{ "one line", "isb", 8 },
		{ "two lines by newline", "isb\nisb", 16 },
		{ "two lines by semicolon", "isb; isb", 16 },
		{ "three lines", "isb\nisb; isb", 24 }
	};
	struct cg_asm description;
	struct zc_buf text;
	struct zc_buf tail;
	struct fixture fx;
	unsigned number;
	unsigned side;
	int ends;

	/* The function is large past 245760 words: the statement takes its words from the 245753 of padding that reach the limit exactly, so one less is near and one more is far. */
	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++) {
		for (side = 0;
		     side < 2;
		     side++) {
			memset(&description, 0, sizeof(description));
			description.text = cases[number].text;
			description.is_basic = 1;
			description.operands = no_operands;

			fixture_open(&fx);
			build_asm_function(&fx, &description, 245753U - cases[number].words + side);
			zc_buf_init(&text);
			a64_emit_body(&fx.func, &fx.module, &text);
			zc_buf_init(&tail);
			expand_lines(&tail, side == 0 ? near_tail : far_tail, fx.function_symbol);
			ends = text_ends_with(&text, (const char *)tail.data);
			if (!ends)
				printf("  in case %s, side %u\n", cases[number].name, side);

			CHECK(ends);
			zc_buf_free(&tail);
			zc_buf_free(&text);
			fixture_close(&fx);
		}
	}
}

/* Checks cbz/cbnz/tbz/tbnz emission, fallthrough inversion and the +-32 KiB TBZ reach boundary (4095, 4096, 4097 words). */
static void
test_a64_emit_test_branch(void)
{
	static const char *const inverted_text[] = {
		".L@F.0:",
		"\tcbnz\tw0, .L@F.2",
		".L@F.1:",
		"\tcbz\tx1, .L@F.3",
		".L@F.2:",
		"\ttbnz\tw2, #5, .L@F.4",
		".L@F.3:",
		"\ttbz\tx3, #40, .L@F.0",
		".L@F.4:",
		"\tret",
		NULL
	};
	static const char *const tbz_near_tail[] = {
		"\ttbz\tw0, #3, .L@F.2",
		".L@F.1:",
		"\tret",
		".L@F.2:",
		"\tret",
		NULL
	};
	static const char *const tbz_far_tail[] = {
		"\ttbnz\tw0, #3, .L@F.c0",
		"\tb\t.L@F.2",
		".L@F.c0:",
		".L@F.1:",
		"\tret",
		".L@F.2:",
		"\tret",
		NULL
	};
	static const char *const cbz_near_tail[] = {
		"\tcbz\tw0, .L@F.2",
		".L@F.1:",
		"\tret",
		".L@F.2:",
		"\tret",
		NULL
	};
	static const char *const cbz_far_tail[] = {
		"\tcbnz\tw0, .L@F.c0",
		"\tb\t.L@F.2",
		".L@F.c0:",
		".L@F.1:",
		"\tret",
		".L@F.2:",
		"\tret",
		NULL
	};
	struct fixture fx;
	struct cg_block *b1;
	struct cg_block *b2;
	struct cg_block *b3;
	struct cg_block *b4;
	struct zc_buf text;
	struct zc_buf tail;
	unsigned padding;
	unsigned n;
	int ends;

	/* Inversion across all four test/compare branches when the fallthrough block is the branch target. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_TEST_BRANCH;
	b1 = cg_block_new(&fx.func);
	b2 = cg_block_new(&fx.func);
	b3 = cg_block_new(&fx.func);
	b4 = cg_block_new(&fx.func);
	add2(fx.block, A64_CBZ, cg_opd_reg(A64_X0, 4), cg_opd_block(1));
	add_inst(fx.block, A64_B, 1, cg_opd_block(2), cg_opd_none(), cg_opd_none());
	add2(b1, A64_CBNZ, cg_opd_reg(A64_X1, 8), cg_opd_block(2));
	add_inst(b1, A64_B, 1, cg_opd_block(3), cg_opd_none(), cg_opd_none());
	add3(b2, A64_TBZ, cg_opd_reg(A64_X2, 4), cg_opd_imm(5, 4), cg_opd_block(3));
	add_inst(b2, A64_B, 1, cg_opd_block(4), cg_opd_none(), cg_opd_none());
	add3(b3, A64_TBNZ, cg_opd_reg(A64_X3, 8), cg_opd_imm(40, 4), cg_opd_block(4));
	add_inst(b3, A64_B, 1, cg_opd_block(0), cg_opd_none(), cg_opd_none());
	add_return(b4);
	expect_text("inverted test-branch", &fx, inverted_text);
	fixture_close(&fx);

	/* TBZ boundary: 4095, 4096 (near) and 4097 (far). Padding + TBZ(2) + B(1) + RET(1) + RET(1) = padding + 5. */
	for (padding = 4090;
	     padding <= 4092;
	     padding++) {
		fixture_open(&fx);
		for (n = 0;
		     n < padding;
		     n++)
			add2(fx.block, A64_MOV, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8));
		add3(fx.block, A64_TBZ, cg_opd_reg(A64_X0, 4), cg_opd_imm(3, 4), cg_opd_block(2));
		add_inst(fx.block, A64_B, 1, cg_opd_block(1), cg_opd_none(), cg_opd_none());
		add_return(cg_block_new(&fx.func));
		add_return(cg_block_new(&fx.func));

		zc_buf_init(&text);
		a64_emit_body(&fx.func, &fx.module, &text);
		zc_buf_init(&tail);
		expand_lines(&tail, padding <= 4091 ? tbz_near_tail : tbz_far_tail, fx.function_symbol);
		ends = text_ends_with(&text, (const char *)tail.data);
		CHECK(ends);
		zc_buf_free(&tail);
		zc_buf_free(&text);
		fixture_close(&fx);
	}

	/* CBZ boundary around 1 MiB limit: 245760 (near) and 245761 (far). Padding + CBZ(2) + B(1) + RET(1) + RET(1) = padding + 5. */
	for (padding = 245755;
	     padding <= 245756;
	     padding++) {
		fixture_open(&fx);
		for (n = 0;
		     n < padding;
		     n++)
			add2(fx.block, A64_MOV, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8));
		add2(fx.block, A64_CBZ, cg_opd_reg(A64_X0, 4), cg_opd_block(2));
		add_inst(fx.block, A64_B, 1, cg_opd_block(1), cg_opd_none(), cg_opd_none());
		add_return(cg_block_new(&fx.func));
		add_return(cg_block_new(&fx.func));

		zc_buf_init(&text);
		a64_emit_body(&fx.func, &fx.module, &text);
		zc_buf_init(&tail);
		expand_lines(&tail, padding == 245755 ? cbz_near_tail : cbz_far_tail, fx.function_symbol);
		ends = text_ends_with(&text, (const char *)tail.data);
		CHECK(ends);
		zc_buf_free(&tail);
		zc_buf_free(&text);
		fixture_close(&fx);
	}
}

/*
 * Checks emission of indexed/extended memory operands and shifted/extended ALU instructions.
 */
static void
test_a64_emit_address_and_alu(void)
{
	static const char *const expected[] = {
		"\tldr\tw0, [x1, x2]\n",
		"\tldr\tw0, [x1, x2, lsl #2]\n",
		"\tldr\tw0, [x1, w2, sxtw]\n",
		"\tldr\tw0, [x1, w2, sxtw #2]\n",
		"\tstr\tx0, [x1, w2, uxtw #3]\n",
		"\tldr\ts0, [x1, x2, lsl #2]\n",
		"\tstr\td0, [x1, w2, sxtw #3]\n",
		"\tadd\tx0, x1, x2, lsl #3\n",
		"\tsub\tw0, w1, w2, lsl #1\n",
		"\tand\tx0, x1, x2, lsl #4\n",
		"\torr\tw0, w1, w2, lsl #2\n",
		"\teor\tx0, x1, x2, lsl #5\n",
		"\tadd\tx0, x1, w2, sxtw\n",
		"\tadd\tx0, x1, w2, sxtw #2\n",
		"\tsub\tx0, x1, w2, uxtw\n",
		"\tsub\tx0, x1, w2, uxtw #3\n",
		NULL
	};
	struct fixture fx;
	struct cg_operand mem;
	struct cg_inst *ci;
	struct zc_buf text;
	struct zc_buf want;
	size_t idx;

	fixture_open(&fx);

	/* [x1, x2] */
	mem = cg_opd_mem(A64_X1, A64_X2, 1, 0, 4);
	add2(fx.block, A64_LDR, cg_opd_reg(A64_X0, 4), mem);

	/* [x1, x2, lsl #2] */
	mem = cg_opd_mem(A64_X1, A64_X2, 4, 0, 4);
	add2(fx.block, A64_LDR, cg_opd_reg(A64_X0, 4), mem);

	/* [x1, w2, sxtw] */
	mem = cg_opd_mem(A64_X1, A64_X2, 1, 0, 4);
	mem.u.mem.extend = CG_MEM_EXT_SXTW;
	add2(fx.block, A64_LDR, cg_opd_reg(A64_X0, 4), mem);

	/* [x1, w2, sxtw #2] */
	mem = cg_opd_mem(A64_X1, A64_X2, 4, 0, 4);
	mem.u.mem.extend = CG_MEM_EXT_SXTW;
	add2(fx.block, A64_LDR, cg_opd_reg(A64_X0, 4), mem);

	/* [x1, w2, uxtw #3] */
	mem = cg_opd_mem(A64_X1, A64_X2, 8, 0, 8);
	mem.u.mem.extend = CG_MEM_EXT_UXTW;
	add2(fx.block, A64_STR, cg_opd_reg(A64_X0, 8), mem);

	/* FP indexed load and store. */
	mem = cg_opd_mem(A64_X1, A64_X2, 4, 0, 4);
	add2(fx.block, A64_LDR, cg_opd_reg(A64_V0, 4), mem);

	mem = cg_opd_mem(A64_X1, A64_X2, 8, 0, 8);
	mem.u.mem.extend = CG_MEM_EXT_SXTW;
	add2(fx.block, A64_STR, cg_opd_reg(A64_V0, 8), mem);

	/* Shifted and extended ALU 4-operand forms. */
	add3(fx.block, A64_ADD, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_reg(A64_X2, 8));
	ci = (struct cg_inst *)zc_vec_at(&fx.block->insts, fx.block->insts.count - 1);
	ci->operand_count = 4;
	ci->op[3] = cg_opd_imm(3, CG_MEM_EXT_NONE);

	add3(fx.block, A64_SUB, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_X1, 4), cg_opd_reg(A64_X2, 4));
	ci = (struct cg_inst *)zc_vec_at(&fx.block->insts, fx.block->insts.count - 1);
	ci->operand_count = 4;
	ci->op[3] = cg_opd_imm(1, CG_MEM_EXT_NONE);

	add3(fx.block, A64_AND, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_reg(A64_X2, 8));
	ci = (struct cg_inst *)zc_vec_at(&fx.block->insts, fx.block->insts.count - 1);
	ci->operand_count = 4;
	ci->op[3] = cg_opd_imm(4, CG_MEM_EXT_NONE);

	add3(fx.block, A64_ORR, cg_opd_reg(A64_X0, 4), cg_opd_reg(A64_X1, 4), cg_opd_reg(A64_X2, 4));
	ci = (struct cg_inst *)zc_vec_at(&fx.block->insts, fx.block->insts.count - 1);
	ci->operand_count = 4;
	ci->op[3] = cg_opd_imm(2, CG_MEM_EXT_NONE);

	add3(fx.block, A64_EOR, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_reg(A64_X2, 8));
	ci = (struct cg_inst *)zc_vec_at(&fx.block->insts, fx.block->insts.count - 1);
	ci->operand_count = 4;
	ci->op[3] = cg_opd_imm(5, CG_MEM_EXT_NONE);

	add3(fx.block, A64_ADD, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_reg(A64_X2, 4));
	ci = (struct cg_inst *)zc_vec_at(&fx.block->insts, fx.block->insts.count - 1);
	ci->operand_count = 4;
	ci->op[3] = cg_opd_imm(0, CG_MEM_EXT_SXTW);

	add3(fx.block, A64_ADD, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_reg(A64_X2, 4));
	ci = (struct cg_inst *)zc_vec_at(&fx.block->insts, fx.block->insts.count - 1);
	ci->operand_count = 4;
	ci->op[3] = cg_opd_imm(2, CG_MEM_EXT_SXTW);

	add3(fx.block, A64_SUB, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_reg(A64_X2, 4));
	ci = (struct cg_inst *)zc_vec_at(&fx.block->insts, fx.block->insts.count - 1);
	ci->operand_count = 4;
	ci->op[3] = cg_opd_imm(0, CG_MEM_EXT_UXTW);

	add3(fx.block, A64_SUB, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X1, 8), cg_opd_reg(A64_X2, 4));
	ci = (struct cg_inst *)zc_vec_at(&fx.block->insts, fx.block->insts.count - 1);
	ci->operand_count = 4;
	ci->op[3] = cg_opd_imm(3, CG_MEM_EXT_UXTW);

	add_return(fx.block);

	zc_buf_init(&text);
	a64_emit_body(&fx.func, &fx.module, &text);

	zc_buf_init(&want);
	for (idx = 0;
	     expected[idx] != NULL;
	     idx++)
		zc_buf_puts(&want, expected[idx]);
	zc_buf_putc(&want, 0);

	CHECK(strstr((const char *)text.data, (const char *)want.data) != NULL);
	if (strstr((const char *)text.data, (const char *)want.data) == NULL)
		printf("  expected in emit output:\n%s  actual:\n%s\n", (const char *)want.data, (const char *)text.data);

	zc_buf_free(&want);
	zc_buf_free(&text);
	fixture_close(&fx);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_a64_emit_registers();
	test_a64_emit_memory_forms();
	test_a64_emit_adrp_lo12_got();
	test_a64_emit_cmn_for_negative_compare();
	test_a64_emit_jump_table();
	test_a64_emit_far_branches();
	test_a64_emit_block_labels();
	test_a64_emit_jump_to_symbol();
	test_a64_emit_opcodes_text();
	test_a64_emit_simple_forms();
	test_a64_emit_c17_forms();
	test_a64_emit_asm();
	test_a64_emit_asm_words();
	test_a64_emit_test_branch();
	test_a64_emit_address_and_alu();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_emit");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
