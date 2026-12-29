/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the riscv64 assembly text.
 *
 * Each test builds a machine function by hand with physical registers, writes
 * it as assembly text and compares the text with lines written by hand from
 * the assembler syntax of the instructions.  "@F" in an expected line stands
 * for the number of the function's symbol, which is part of every label.
 *
 * The text is also given to the riscv64 assembler of this tool set, and the
 * words it makes are compared with words written by hand from the encoding
 * tables of the instruction set manual, or decoded by the independent decoder.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"
#include "tests/rvdec.h"

/* The registers of the calling convention the tests name that rv.h does not: x(number), by hardware number. */
#define TX_S1	((cg_reg)(RV_X0 + 9))
#define TX_A1	((cg_reg)(RV_X0 + 11))
#define TX_A2	((cg_reg)(RV_X0 + 12))
#define TX_A3	((cg_reg)(RV_X0 + 13))
#define TX_A4	((cg_reg)(RV_X0 + 14))
#define TX_A5	((cg_reg)(RV_X0 + 15))
#define TX_A6	((cg_reg)(RV_X0 + 16))
#define TX_A7	((cg_reg)(RV_X0 + 17))
#define TX_T1	((cg_reg)(RV_X0 + 6))
#define TX_T2	((cg_reg)(RV_X0 + 7))
#define TX_T3	((cg_reg)(RV_X0 + 28))

/* The floating-point registers by hardware number. */
#define TF(number)	((cg_reg)(RV_F0 + (number)))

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

/* The scratch file the assembler's messages are written to, opened on first use. */
static FILE *diagnostic_stream;

/* Starts a module with the object "g" and the function "f" (numbers 0 and 1), and an empty machine function for "f". */
static void
fixture_open(
	struct fixture *fx)
{
	/* The module of the riscv64 target and its two symbols; the function is not number 0. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_rv_emit", stderr);
	ir_module_init(&fx->module, &zc_target_riscv64, &fx->diag);
	fx->data_symbol = ir_symbol_get(&fx->module, "g", IR_SYM_OBJECT);
	fx->function_symbol = ir_symbol_get(&fx->module, "f", IR_SYM_FUNCTION);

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

/* Returns a register operand. */
static struct cg_operand
reg(
	cg_reg number)
{
	/* Register operands are eight bytes wide in the machine code of this target. */
	return cg_opd_reg(number, 8);
}

/* Returns an immediate operand. */
static struct cg_operand
imm(
	int64_t value)
{
	/* Immediate operands are eight bytes wide too. */
	return cg_opd_imm(value, 8);
}

/* Returns a memory operand base + disp. */
static struct cg_operand
mem(
	cg_reg base,
	int64_t disp)
{
	/* The access size does not change the text. */
	return cg_opd_mem(base, CG_REG_NONE, 1, disp, 8);
}

/* Appends an instruction of up to four operands to a block. */
static void
add_inst(
	struct cg_block *block,
	uint32_t opcode,
	unsigned count,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third,
	struct cg_operand fourth)
{
	struct cg_inst *inst;

	/* The operands go in written order. */
	inst = cg_append(block, opcode, count, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
	inst->op[3] = fourth;
}

/* Appends an instruction with one operand. */
static void
add1(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first)
{
	/* The other operands are unused. */
	add_inst(block, opcode, 1, first, cg_opd_none(), cg_opd_none(), cg_opd_none());
}

/* Appends an instruction with two operands. */
static void
add2(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	/* The other operands are unused. */
	add_inst(block, opcode, 2, first, second, cg_opd_none(), cg_opd_none());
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
	/* The fourth operand is unused. */
	add_inst(block, opcode, 3, first, second, third, cg_opd_none());
}

/* Appends an instruction with four operands. */
static void
add4(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third,
	struct cg_operand fourth)
{
	/* All four operands are used. */
	add_inst(block, opcode, 4, first, second, third, fourth);
}

/* Appends a return. */
static void
add_return(
	struct cg_block *block)
{
	/* The return's operand is the mask of the registers it returns in. */
	add1(block, RV_RET, imm(0));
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

/* Writes the machine function of a fixture as text, ended by a NUL. */
static void
write_body(
	struct fixture *fx,
	struct zc_buf *actual)
{
	/* The text of the body. */
	zc_buf_init(actual);
	rv_emit_body(&fx->func, &fx->module, actual);
	zc_buf_putc(actual, 0);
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
	write_body(fx, &actual);

	/* The hand-written text. */
	zc_buf_init(&expected);
	expand_lines(&expected, expected_lines, fx->function_symbol);
	compare_text(name, (const char *)actual.data, (const char *)expected.data);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
}

/* Compares the machine function's text with a text held in a buffer that ends with a NUL. */
static void
expect_buffer(
	const char *name,
	struct fixture *fx,
	struct zc_buf *expected)
{
	struct zc_buf actual;
	struct zc_buf wanted;
	const char *text;

	/* The text of the body. */
	write_body(fx, &actual);

	/* The hand-written one, with the marker replaced by the function's symbol number. */
	zc_buf_init(&wanted);
	text = (const char *)expected->data;
	while (*text != '\0') {
		if (text[0] == '@' && text[1] == 'F') {
			zc_buf_printf(&wanted, "%u", (unsigned)fx->function_symbol);
			text += 2;
		} else {
			zc_buf_putc(&wanted, *text);
			text++;
		}
	}

	zc_buf_putc(&wanted, 0);
	compare_text(name, (const char *)actual.data, (const char *)wanted.data);
	zc_buf_free(&wanted);
	zc_buf_free(&actual);
}

/* Opens the scratch file the assembler's messages go to, once. */
static void
open_diagnostic_stream(void)
{
	/* The file is made on first use and kept for every later assembly. */
	if (diagnostic_stream == NULL)
		diagnostic_stream = tmpfile();

	/* The tests cannot run without somewhere to put the messages. */
	if (diagnostic_stream == NULL)
		zc_internal_error(__FILE__, __LINE__, "cannot open a scratch file");
}

/* Prints the messages the assembler wrote to the scratch file. */
static void
report_diagnostics(void)
{
	char buffer[256];
	size_t count;

	/* Reads the file from its start; nothing was written when the assembler had no message. */
	fflush(diagnostic_stream);
	rewind(diagnostic_stream);
	count = fread(buffer, 1, sizeof(buffer) - 1, diagnostic_stream);
	buffer[count] = '\0';
	printf("  assembler: %s\n", buffer);
}

/*
 * Assembles the text of a machine function with the riscv64 assembler of this tool set.
 *
 * Returns 1 and the object when it assembled without an error, 0 otherwise (the object is then freed).
 */
static int
assemble_body(
	const char *name,
	struct fixture *fx,
	struct zc_obj *obj)
{
	struct zc_buf actual;
	struct zc_buf text;
	struct zc_diag diag;
	int status;

	/* The text of the body, in the text section. */
	write_body(fx, &actual);
	zc_buf_init(&text);
	zc_buf_puts(&text, ".text\n");
	zc_buf_puts(&text, (const char *)actual.data);

	/* Assembles it with a diagnostic sink of its own. */
	open_diagnostic_stream();
	zc_diag_init(&diag, "test_rv_emit", diagnostic_stream);
	zc_obj_init(obj, &zc_target_riscv64);
	status = as_assemble_ops("emit.s", (const char *)text.data, text.length, &zc_target_riscv64, &rv_as_target_ops, obj, &diag);
	zc_buf_free(&actual);
	zc_buf_free(&text);

	/* An error is a failed check that names the case. */
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		printf("  case %s did not assemble\n", name);
		report_diagnostics();
		check_fail(__FILE__, __LINE__, "the emitted text assembles");
		zc_obj_free(obj);
		return 0;
	}

	return 1;
}

/* Returns the text section of an assembled object. */
static const struct zc_obj_section *
text_section(
	const struct zc_obj *obj)
{
	uint32_t index;

	/* The assembler always creates it. */
	index = zc_obj_find_section(obj, ".text");
	return zc_obj_section_at(obj, index);
}

/* Returns the instruction word at a word index of a section, least significant byte first. */
static uint32_t
word_at(
	const struct zc_obj_section *section,
	size_t index)
{
	const unsigned char *bytes;

	/* The four bytes of the word, the first being the lowest. */
	bytes = (const unsigned char *)section->data.data + index * 4;
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Checks that the word at an index decodes to the mnemonic and the registers (hardware numbers, in written order; -1 for a position that is not checked). */
static void
check_decoded(
	const struct zc_obj_section *section,
	size_t index,
	const char *mnemonic,
	int first,
	int second,
	int third)
{
	struct rvdec_inst decoded;
	int expected[3];
	unsigned position;
	int status;
	int number;

	/* The word must be an instruction the decoder knows. */
	expected[0] = first;
	expected[1] = second;
	expected[2] = third;
	status = rvdec_decode(word_at(section, index), &decoded);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* The mnemonic. */
	CHECK_STR(decoded.mnemonic, mnemonic);

	/* The registers, as the number within the register file; a memory operand is its base register. */
	for (position = 0;
	     position < 3;
	     position++) {
		if (expected[position] < 0)
			continue;

		number = -2;
		if (decoded.op[position].kind == RV_OPD_XREG)
			number = (int)(decoded.op[position].reg - RV_X0);
		else if (decoded.op[position].kind == RV_OPD_FREG)
			number = (int)(decoded.op[position].reg - RV_F0);
		else if (decoded.op[position].kind == RV_OPD_MEM)
			number = (int)(decoded.op[position].reg - RV_X0);

		CHECK_I64(number, expected[position]);
	}
}

/* Runs a function that must stop on an internal error, in a child process; checks that the child did not return normally. */
static void
expect_stop(
	const char *name,
	void (*body)(void))
{
	pid_t child;
	int status;

	/* A fork makes the stop harmless to the test program. */
	fflush(stdout);
	fflush(stderr);
	child = fork();
	if (child == 0) {
		/* The child keeps its messages to itself, and leaves no core file when the program aborts. */
		check_child_no_core();
		if (freopen("/dev/null", "w", stderr) == NULL)
			_exit(0);

		body();
		_exit(0);
	}

	/* Waits for it. */
	CHECK(child > 0);
	if (child < 0)
		return;

	waitpid(child, &status, 0);
	check_count++;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
		printf("  case %s did not stop\n", name);
		check_fail(__FILE__, __LINE__, "the case stops on an internal error");
	}
}

/* Checks the names of the registers by number, and the instructions of the integer register forms. */
static void
test_rv_emit_registers(void)
{
	static const char *const x_names[32] = {
		"zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
		"a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"
	};
	static const char *const f_names[32] = {
		"ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7", "fs0", "fs1", "fa0", "fa1", "fa2", "fa3", "fa4", "fa5",
		"fa6", "fa7", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7", "fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11"
	};
	struct operation {
		uint32_t opcode;
		const char *mnemonic;
	};
	static const struct operation three_registers[] = {
		{ RV_ADD, "add" }, { RV_ADDW, "addw" }, { RV_SUB, "sub" }, { RV_SUBW, "subw" },
		{ RV_AND, "and" }, { RV_OR, "or" }, { RV_XOR, "xor" },
		{ RV_SLL, "sll" }, { RV_SLLW, "sllw" }, { RV_SRL, "srl" }, { RV_SRLW, "srlw" },
		{ RV_SRA, "sra" }, { RV_SRAW, "sraw" }, { RV_SLT, "slt" }, { RV_SLTU, "sltu" },
		{ RV_MUL, "mul" }, { RV_MULW, "mulw" }, { RV_DIV, "div" }, { RV_DIVU, "divu" },
		{ RV_DIVW, "divw" }, { RV_DIVUW, "divuw" }, { RV_REM, "rem" }, { RV_REMU, "remu" },
		{ RV_REMW, "remw" }, { RV_REMUW, "remuw" }
	};
	static const struct operation with_immediate[] = {
		{ RV_ADDI, "addi" }, { RV_ADDIW, "addiw" }, { RV_ANDI, "andi" }, { RV_ORI, "ori" },
		{ RV_XORI, "xori" }, { RV_SLTI, "slti" }, { RV_SLTIU, "sltiu" }
	};
	static const struct operation shifts[] = {
		{ RV_SLLI, "slli" }, { RV_SLLIW, "slliw" }, { RV_SRLI, "srli" }, { RV_SRLIW, "srliw" },
		{ RV_SRAI, "srai" }, { RV_SRAIW, "sraiw" }
	};
	struct fixture fx;
	struct zc_buf expected;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	unsigned number;
	char line[80];

	/* Every register has the name the calling convention gives it, and the size does not matter. */
	for (number = 0;
	     number < 32;
	     number++) {
		CHECK_STR(rv_register_name((cg_reg)(RV_X0 + number), 8), x_names[number]);
		CHECK_STR(rv_register_name((cg_reg)(RV_X0 + number), 4), x_names[number]);
		CHECK_STR(rv_register_name((cg_reg)(RV_F0 + number), 8), f_names[number]);
		CHECK_STR(rv_register_name((cg_reg)(RV_F0 + number), 4), f_names[number]);
	}

	/* The named registers of the backend are the registers of those names. */
	CHECK_STR(rv_register_name(RV_ZERO, 8), "zero");
	CHECK_STR(rv_register_name(RV_RA, 8), "ra");
	CHECK_STR(rv_register_name(RV_SP, 8), "sp");
	CHECK_STR(rv_register_name(RV_S0, 8), "s0");
	CHECK_STR(rv_register_name(RV_A0, 8), "a0");
	CHECK_STR(rv_register_name(RV_T4, 8), "t4");
	CHECK_STR(rv_register_name(RV_T5, 8), "t5");
	CHECK_STR(rv_register_name(RV_T6, 8), "t6");
	CHECK_STR(rv_register_name(RV_FA0, 8), "fa0");
	CHECK_STR(rv_register_name(RV_FT10, 8), "ft10");
	CHECK_STR(rv_register_name(RV_FT11, 8), "ft11");

	/* The instructions of three registers, one immediate and the shifts are written destination first. */
	fixture_open(&fx);
	zc_buf_init(&expected);
	zc_buf_puts(&expected, ".L@F.0:\n");
	for (number = 0;
	     number < sizeof(three_registers) / sizeof(three_registers[0]);
	     number++) {
		add3(fx.block, three_registers[number].opcode, reg(RV_A0), reg(TX_A1), reg(RV_T6));
		sprintf(line, "\t%s\ta0, a1, t6\n", three_registers[number].mnemonic);
		zc_buf_puts(&expected, line);
	}

	for (number = 0;
	     number < sizeof(with_immediate) / sizeof(with_immediate[0]);
	     number++) {
		add3(fx.block, with_immediate[number].opcode, reg(RV_S0), reg(RV_SP), imm(-5));
		sprintf(line, "\t%s\ts0, sp, -5\n", with_immediate[number].mnemonic);
		zc_buf_puts(&expected, line);
	}

	for (number = 0;
	     number < sizeof(shifts) / sizeof(shifts[0]);
	     number++) {
		add3(fx.block, shifts[number].opcode, reg(RV_T0), reg(TX_T1), imm(31));
		sprintf(line, "\t%s\tt0, t1, 31\n", shifts[number].mnemonic);
		zc_buf_puts(&expected, line);
	}

	/* The moves, the stack pointer forms and the upper immediate. */
	add2(fx.block, RV_MV, reg(TX_S1), reg(RV_RA));
	add2(fx.block, RV_LUI, reg(TX_A5), imm(1048575));
	add1(fx.block, RV_SUB_SP, reg(TX_T3));
	add1(fx.block, RV_SP_SAVE, reg(TX_A2));
	add1(fx.block, RV_SP_RESTORE, reg(TX_A3));
	add_return(fx.block);
	zc_buf_puts(&expected, "\tmv\ts1, ra\n");
	zc_buf_puts(&expected, "\tlui\ta5, 1048575\n");
	zc_buf_puts(&expected, "\tsub\tsp, sp, t3\n");
	zc_buf_puts(&expected, "\tmv\ta2, sp\n");
	zc_buf_puts(&expected, "\tmv\tsp, a3\n");
	zc_buf_puts(&expected, "\tret\n");
	zc_buf_putc(&expected, 0);
	expect_buffer("integer forms", &fx, &expected);
	zc_buf_free(&expected);

	/* The text assembles, and the first words are the instructions of the hand-made encodings: add a0, a1, t6 is 0x01F58533. */
	if (assemble_body("integer forms", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(word_at(section, 0), 0x01F58533UL);
		check_decoded(section, 1, "addw", 10, 11, 31);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);
}

/* Checks the offset(base) forms of loads and stores, and the offsets at the ends of the 12-bit range. */
static void
test_rv_emit_memory_forms(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tlb\ta0, 8(sp)",
		"\tlh\ta1, -16(s0)",
		"\tlw\ta2, 0(t4)",
		"\tld\ta0, 8(sp)",
		"\tlbu\ta3, 2047(a4)",
		"\tlhu\ta3, -2048(a4)",
		"\tlwu\ta5, 4(t0)",
		"\tsb\ta0, 1(sp)",
		"\tsh\ta1, 2(s0)",
		"\tsw\ta2, -4(t4)",
		"\tsd\tra, 8(sp)",
		"\tflw\tfa0, 4(a0)",
		"\tfld\tft11, -8(s0)",
		"\tfsw\tfs11, 0(sp)",
		"\tfsd\tfa7, 16(a1)",
		NULL
	};
	struct fixture fx;
	struct zc_obj obj;
	const struct zc_obj_section *section;

	/* Every load and store is "register, offset(base)", the stores too, with the offset written even when it is zero. */
	fixture_open(&fx);
	add2(fx.block, RV_LB, reg(RV_A0), mem(RV_SP, 8));
	add2(fx.block, RV_LH, reg(TX_A1), mem(RV_S0, -16));
	add2(fx.block, RV_LW, reg(TX_A2), mem(RV_T4, 0));
	add2(fx.block, RV_LD, reg(RV_A0), mem(RV_SP, 8));
	add2(fx.block, RV_LBU, reg(TX_A3), mem(TX_A4, 2047));
	add2(fx.block, RV_LHU, reg(TX_A3), mem(TX_A4, -2048));
	add2(fx.block, RV_LWU, reg(TX_A5), mem(RV_T0, 4));
	add2(fx.block, RV_SB, mem(RV_SP, 1), reg(RV_A0));
	add2(fx.block, RV_SH, mem(RV_S0, 2), reg(TX_A1));
	add2(fx.block, RV_SW, mem(RV_T4, -4), reg(TX_A2));
	add2(fx.block, RV_SD, mem(RV_SP, 8), reg(RV_RA));
	add2(fx.block, RV_FLW, reg(RV_FA0), mem(RV_A0, 4));
	add2(fx.block, RV_FLD, reg(RV_FT11), mem(RV_S0, -8));
	add2(fx.block, RV_FSW, mem(RV_SP, 0), reg(TF(27)));
	add2(fx.block, RV_FSD, mem(TX_A1, 16), reg(TF(17)));
	expect_text("memory forms", &fx, expected);

	/* The whole set assembles. */
	if (assemble_body("loads and stores", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 4 * 15);
		check_decoded(section, 1, "lh", 11, 8, -1);
		check_decoded(section, 5, "lhu", 13, 14, -1);
		check_decoded(section, 7, "sb", 10, 2, -1);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/* The words of ld a0, 8(sp) and sd ra, 8(sp): the I and S formats of the manual give 0x00813503 and 0x00113423. */
	fixture_open(&fx);
	add2(fx.block, RV_LD, reg(RV_A0), mem(RV_SP, 8));
	add2(fx.block, RV_SD, mem(RV_SP, 8), reg(RV_RA));
	if (assemble_body("ld and sd", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 8);
		CHECK_U64(word_at(section, 0), 0x00813503UL);
		CHECK_U64(word_at(section, 1), 0x00113423UL);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);
}

/* Checks the auipc and addi pair of a local address: the labels count from 0 and the addend is written. */
static void
test_rv_emit_pcrel_pair(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		".L@F.p0:",
		"\tauipc\ta0, %pcrel_hi(g+8)",
		"\taddi\ta0, a0, %pcrel_lo(.L@F.p0)",
		".L@F.p1:",
		"\tauipc\ts1, %pcrel_hi(g)",
		"\taddi\ts1, s1, %pcrel_lo(.L@F.p1)",
		".L@F.p2:",
		"\tauipc\tt6, %pcrel_hi(g-4)",
		"\taddi\tt6, t6, %pcrel_lo(.L@F.p2)",
		"\tret",
		NULL
	};
	struct fixture fx;
	struct zc_obj obj;
	const struct zc_obj_section *section;

	/* Three addresses of the same symbol, with an addend, none and a negative one. */
	fixture_open(&fx);
	add2(fx.block, RV_LA, reg(RV_A0), cg_opd_sym(fx.data_symbol + 1, 8, CG_REF_PCREL));
	add2(fx.block, RV_LA, reg(TX_S1), cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_PCREL));
	add2(fx.block, RV_LA, reg(RV_T6), cg_opd_sym(fx.data_symbol + 1, -4, CG_REF_PCREL));
	add_return(fx.block);
	expect_text("pcrel pairs", &fx, expected);

	/* The text assembles to six words and a return, and the first is auipc a0, 0 (0x00000517) with a relocation for its high part. */
	if (assemble_body("pcrel pairs", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 28);
		CHECK_U64(word_at(section, 0), 0x00000517UL);
		check_decoded(section, 1, "addi", 10, 10, -1);
		CHECK_U64(section->relocs.count, 6);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);
}

/* Checks the auipc and ld pair of an address through the GOT. */
static void
test_rv_emit_got_pair(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		".L@F.p0:",
		"\tauipc\ta0, %got_pcrel_hi(g)",
		"\tld\ta0, %pcrel_lo(.L@F.p0)(a0)",
		".L@F.p1:",
		"\tauipc\tt5, %got_pcrel_hi(g)",
		"\tld\tt5, %pcrel_lo(.L@F.p1)(t5)",
		NULL
	};
	struct fixture fx;
	struct zc_obj obj;
	const struct zc_obj_section *section;

	/* The addend of a GOT reference is not written: the slot holds the symbol's own address. */
	fixture_open(&fx);
	add2(fx.block, RV_LA, reg(RV_A0), cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_GOT));
	add2(fx.block, RV_LA, reg(RV_T5), cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_GOT));
	expect_text("got pairs", &fx, expected);

	/* The text assembles, and the second word is ld a0, 0(a0): 0x00053503 (I format, funct3 3, rd 10, rs1 10). */
	if (assemble_body("got pairs", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 16);
		CHECK_U64(word_at(section, 1), 0x00053503UL);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);
}

/* Checks the calls, the returns and the jump: a direct call goes through the PLT, an indirect one through a register. */
static void
test_rv_emit_call_forms(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tcall\tg@plt",
		"\tjalr\tra, 0(a5)",
		"\tjalr\tra, 0(t3)",
		"\tj\t.L@F.0",
		".L@F.1:",
		"\tret",
		NULL
	};
	struct fixture fx;
	struct cg_block *second;
	struct zc_obj obj;
	const struct zc_obj_section *section;

	/* The packed registers of a call do not show in the text. */
	fixture_open(&fx);
	add2(fx.block, RV_CALL, cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_CALL), imm(0x1234));
	add2(fx.block, RV_CALLR, reg(TX_A5), imm(1));
	add2(fx.block, RV_CALLR, reg(TX_T3), imm(0));
	add1(fx.block, RV_J, cg_opd_block(0));
	second = cg_block_new(&fx.func);
	add1(second, RV_RET, imm(0));
	expect_text("calls", &fx, expected);

	/* The text assembles: a call is two words with a relocation, jalr ra, 0(a5) is 0x000780E7, and the jump back 16 bytes to the start is one word (a jump to the next block would not be written). */
	if (assemble_body("calls", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 24);
		CHECK_U64(word_at(section, 2), 0x000780E7UL);
		check_decoded(section, 3, "jalr", 1, -1, -1);
		CHECK_U64(word_at(section, 4), 0xFF1FF06FUL);
		CHECK_U64(word_at(section, 5), 0x00008067UL);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);
}

/* Checks the constants: one instruction up to 2047, lui and addiw to 32 bits, and a shifted sequence beyond. */
static void
test_rv_emit_li_sequences(void)
{
	struct value_case {
		int64_t value;
		const char *lines;
	};
	static const struct value_case cases[] = {
		{ 0, "\taddi\ta0, zero, 0\n" },
		{ 1, "\taddi\ta0, zero, 1\n" },
		{ -1, "\taddi\ta0, zero, -1\n" },
		{ 2047, "\taddi\ta0, zero, 2047\n" },
		{ -2048, "\taddi\ta0, zero, -2048\n" },
		{ 2048, "\tlui\ta0, 1\n\taddiw\ta0, a0, -2048\n" },
		{ -2049, "\tlui\ta0, 1048575\n\taddiw\ta0, a0, 2047\n" },
		{ 4096, "\tlui\ta0, 1\n" },
		{ 0x7FFFFFFFL, "\tlui\ta0, 524288\n\taddiw\ta0, a0, -1\n" },
		{ 0x100000000L, "\taddi\ta0, zero, 1\n\tslli\ta0, a0, 32\n" },
		{ 0x100000001L, "\taddi\ta0, zero, 1\n\tslli\ta0, a0, 32\n\taddi\ta0, a0, 1\n" }
	};
	struct fixture fx;
	struct zc_buf expected;
	struct zc_obj obj;
	struct zc_obj reference;
	const struct zc_obj_section *section;
	const struct zc_obj_section *reference_section;
	struct zc_diag diag;
	char text[96];
	unsigned number;
	int status;
	int64_t value;
	int64_t samples[6];

	/* Each constant is the sequence the manual's rules give: the hand-derived lines. */
	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++) {
		fixture_open(&fx);
		add2(fx.block, RV_LI, reg(RV_A0), imm(cases[number].value));
		zc_buf_init(&expected);
		zc_buf_puts(&expected, ".L@F.0:\n");
		zc_buf_puts(&expected, cases[number].lines);
		zc_buf_putc(&expected, 0);
		sprintf(text, "li %ld", (long)cases[number].value);
		expect_buffer(text, &fx, &expected);
		zc_buf_free(&expected);
		fixture_close(&fx);
	}

	/* The destination register is named in every line. */
	fixture_open(&fx);
	add2(fx.block, RV_LI, reg(RV_T6), imm(0x100000001L));
	zc_buf_init(&expected);
	zc_buf_puts(&expected, ".L@F.0:\n\taddi\tt6, zero, 1\n\tslli\tt6, t6, 32\n\taddi\tt6, t6, 1\n");
	zc_buf_putc(&expected, 0);
	expect_buffer("li into t6", &fx, &expected);
	zc_buf_free(&expected);
	fixture_close(&fx);

	/* Constants of every length assemble to the words the assembler's own li makes. */
	samples[0] = 0x123456789ABCDEF0L;
	samples[1] = -0x123456789ABCDEF0L;
	samples[2] = 0x7FFFF800L;
	samples[3] = -0x80000000L;
	samples[4] = 0x0000800000000000L;
	samples[5] = -0x7FFFFFFFFFFFFFFFL;
	for (number = 0;
	     number < 6;
	     number++) {
		value = samples[number];
		fixture_open(&fx);
		add2(fx.block, RV_LI, reg(RV_A0), imm(value));
		sprintf(text, "li constant %ld", (long)value);
		if (assemble_body(text, &fx, &obj)) {
			/* The reference is the assembler's own pseudo-instruction for the same value. */
			open_diagnostic_stream();
			zc_diag_init(&diag, "test_rv_emit", diagnostic_stream);
			zc_obj_init(&reference, &zc_target_riscv64);
			sprintf(text, ".text\nli a0, %ld\n", (long)value);
			status = as_assemble_ops("ref.s", text, strlen(text), &zc_target_riscv64, &rv_as_target_ops, &reference, &diag);
			CHECK_I64(status, 0);
			section = text_section(&obj);
			reference_section = text_section(&reference);
			CHECK_U64(section->data.length, reference_section->data.length);
			if (section->data.length == reference_section->data.length)
				CHECK(memcmp(section->data.data, reference_section->data.data, section->data.length) == 0);

			zc_obj_free(&reference);
			zc_obj_free(&obj);
		}

		fixture_close(&fx);
	}
}

/* Checks the table jump: the seven instructions, the label of the table, and one word for each target. */
static void
test_rv_emit_jump_table(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		".L@F.p0:",
		"\tauipc\tt4, %pcrel_hi(.L@F.j0)",
		"\taddi\tt4, t4, %pcrel_lo(.L@F.p0)",
		"\tslli\ta0, a0, 2",
		"\tadd\ta0, t4, a0",
		"\tlw\ta0, 0(a0)",
		"\tadd\ta0, t4, a0",
		"\tjr\ta0",
		"\t.p2align\t2",
		".L@F.j0:",
		"\t.word\t.L@F.1-.L@F.j0",
		"\t.word\t.L@F.2-.L@F.j0",
		"\t.word\t.L@F.1-.L@F.j0",
		".L@F.1:",
		"\tret",
		".L@F.2:",
		".L@F.p1:",
		"\tauipc\tt4, %pcrel_hi(.L@F.j3)",
		"\taddi\tt4, t4, %pcrel_lo(.L@F.p1)",
		"\tslli\ta1, a1, 2",
		"\tadd\ta1, t4, a1",
		"\tlw\ta1, 0(a1)",
		"\tadd\ta1, t4, a1",
		"\tjr\ta1",
		"\t.p2align\t2",
		".L@F.j3:",
		"\t.word\t.L@F.3-.L@F.j3",
		".L@F.3:",
		"\tret",
		NULL
	};
	struct fixture fx;
	struct cg_block *block;
	struct zc_obj obj;
	const struct zc_obj_section *section;

	/* Two table jumps: the tables are numbered by the instruction, the labels of the auipc by the order they are written. */
	fixture_open(&fx);
	add3(fx.block, RV_JMP_TABLE, reg(RV_A0), reg(RV_T4), imm(0));
	add1(fx.block, RV_JT_TARGET, cg_opd_block(1));
	add1(fx.block, RV_JT_TARGET, cg_opd_block(2));
	add1(fx.block, RV_JT_TARGET, cg_opd_block(1));
	block = cg_block_new(&fx.func);
	add_return(block);
	block = cg_block_new(&fx.func);
	add3(block, RV_JMP_TABLE, reg(TX_A1), reg(RV_T4), imm(3));
	add1(block, RV_JT_TARGET, cg_opd_block(3));
	block = cg_block_new(&fx.func);
	add_return(block);
	expect_text("jump tables", &fx, expected);

	/*
	 * The text assembles.  The first jump is 28 bytes of code at offset 0, then three words (offsets 28, 32, 36), the return of block 1 at 40,
	 * and block 2 begins at 44.  The entries are the distances from the table (offset 28): 40 - 28 = 12, 44 - 28 = 16 and 12 again.
	 */
	if (assemble_body("jump tables", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(word_at(section, 7), 12);
		CHECK_U64(word_at(section, 8), 16);
		CHECK_U64(word_at(section, 9), 12);
		check_decoded(section, 2, "slli", 10, 10, -1);
		check_decoded(section, 3, "add", 10, 29, 10);
		check_decoded(section, 4, "lw", 10, 10, -1);
		check_decoded(section, 5, "add", 10, 29, 10);
		check_decoded(section, 6, "jalr", 0, 10, -1);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);
}

/* Checks the labels of blocks: every block has one, the function's symbol number is in it, and a jump to the next block is left out. */
static void
test_rv_emit_block_labels(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tbeq\ta0, zero, .L@F.2",
		".L@F.1:",
		".L@F.2:",
		"\tret",
		".L@F.3:",
		NULL
	};
	struct fixture fx;
	struct cg_block *block;
	struct zc_buf actual;
	const char *text;
	char first_label[32];

	/* Three blocks and an empty one: all labelled, in order. */
	fixture_open(&fx);
	add4(fx.block, RV_BCC, imm(RV_CC_EQ), reg(RV_A0), reg(RV_ZERO), cg_opd_block(2));
	add1(fx.block, RV_J, cg_opd_block(1));
	block = cg_block_new(&fx.func);
	add1(block, RV_J, cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add_return(block);
	cg_block_new(&fx.func);
	expect_text("block labels", &fx, expected);

	/* The number in the label is the function's symbol number, whatever it is, not a count of blocks. */
	write_body(&fx, &actual);
	text = (const char *)actual.data;
	sprintf(first_label, ".L%u.0:\n", (unsigned)fx.function_symbol);
	CHECK(strncmp(text, first_label, strlen(first_label)) == 0);
	CHECK(fx.function_symbol != 0);
	zc_buf_free(&actual);
	fixture_close(&fx);
}

/* Checks that a jump to the next block is left out only when it ends its block: one that another instruction follows is kept. */
static void
test_rv_emit_jump_before_instruction(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tj\t.L@F.1",
		"\tret",
		".L@F.1:",
		"\tret",
		NULL
	};
	struct fixture fx;
	struct cg_block *second;

	/* Block 0 jumps to block 1 and then returns; block 1 returns. */
	fixture_open(&fx);
	second = cg_block_new(&fx.func);
	add1(fx.block, RV_J, cg_opd_block(1));
	add_return(fx.block);
	add_return(second);
	expect_text("jump before an instruction", &fx, expected);
	fixture_close(&fx);
}

/* Checks the floating-point forms: the sign-injection moves name the source twice, a conversion to an integer rounds toward zero. */
static void
test_rv_emit_fp_rounding(void)
{
	static const char *const expected[] = {
		".L@F.0:",
		"\tfsgnj.s\tfa0, fa1, fa1",
		"\tfsgnj.d\tft10, fs0, fs0",
		"\tfsgnjn.s\tfa2, fa3, fa3",
		"\tfsgnjn.d\tft11, fa7, fa7",
		"\tfadd.s\tfa0, fa1, fa2",
		"\tfadd.d\tfa0, fa1, fa2",
		"\tfsub.s\tfa0, fa1, fa2",
		"\tfsub.d\tfa0, fa1, fa2",
		"\tfmul.s\tfa0, fa1, fa2",
		"\tfmul.d\tfa0, fa1, fa2",
		"\tfdiv.s\tfa0, fa1, fa2",
		"\tfdiv.d\tfa0, fa1, fa2",
		"\tfeq.s\ta0, fa1, fa2",
		"\tfeq.d\ta0, fa1, fa2",
		"\tflt.s\ta0, fa1, fa2",
		"\tflt.d\ta0, fa1, fa2",
		"\tfle.s\ta0, fa1, fa2",
		"\tfle.d\ta0, fa1, fa2",
		"\tfcvt.s.d\tfa0, fa1",
		"\tfcvt.d.s\tfa0, fa1",
		"\tfcvt.w.s\ta0, fa1, rtz",
		"\tfcvt.wu.s\ta0, fa1, rtz",
		"\tfcvt.l.s\ta0, fa1, rtz",
		"\tfcvt.lu.s\ta0, fa1, rtz",
		"\tfcvt.w.d\ta0, fa1, rtz",
		"\tfcvt.wu.d\ta0, fa1, rtz",
		"\tfcvt.l.d\ta0, fa1, rtz",
		"\tfcvt.lu.d\ta0, fa1, rtz",
		"\tfcvt.s.w\tfa0, a1",
		"\tfcvt.s.wu\tfa0, a1",
		"\tfcvt.s.l\tfa0, a1",
		"\tfcvt.s.lu\tfa0, a1",
		"\tfcvt.d.w\tfa0, a1",
		"\tfcvt.d.wu\tfa0, a1",
		"\tfcvt.d.l\tfa0, a1",
		"\tfcvt.d.lu\tfa0, a1",
		"\tfmv.x.w\ta0, fa1",
		"\tfmv.x.d\ta0, fa1",
		"\tfmv.w.x\tfa0, a1",
		"\tfmv.d.x\tfa0, a1",
		NULL
	};
	struct fixture fx;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	uint32_t opcode;

	/* The register moves and negations. */
	fixture_open(&fx);
	add2(fx.block, RV_FMV_S, reg(RV_FA0), reg(TF(11)));
	add2(fx.block, RV_FMV_D, reg(RV_FT10), reg(TF(8)));
	add2(fx.block, RV_FNEG_S, reg(TF(12)), reg(TF(13)));
	add2(fx.block, RV_FNEG_D, reg(RV_FT11), reg(TF(17)));

	/* The arithmetic, in the order of enum rv_op: add, sub, mul and div, single then double. */
	for (opcode = RV_FADD_S;
	     opcode <= RV_FDIV_D;
	     opcode++)
		add3(fx.block, opcode, reg(RV_FA0), reg(TF(11)), reg(TF(12)));

	/* The comparisons write an integer register. */
	for (opcode = RV_FEQ_S;
	     opcode <= RV_FLE_D;
	     opcode++)
		add3(fx.block, opcode, reg(RV_A0), reg(TF(11)), reg(TF(12)));

	/* The conversions between the two floating widths, then to an integer (with the rounding mode), then from an integer. */
	add2(fx.block, RV_FCVT_S_D, reg(RV_FA0), reg(TF(11)));
	add2(fx.block, RV_FCVT_D_S, reg(RV_FA0), reg(TF(11)));
	for (opcode = RV_FCVT_W_S;
	     opcode <= RV_FCVT_LU_D;
	     opcode++)
		add2(fx.block, opcode, reg(RV_A0), reg(TF(11)));

	for (opcode = RV_FCVT_S_W;
	     opcode <= RV_FCVT_D_LU;
	     opcode++)
		add2(fx.block, opcode, reg(RV_FA0), reg(TX_A1));

	/* The moves between the register files. */
	add2(fx.block, RV_FMV_X_W, reg(RV_A0), reg(TF(11)));
	add2(fx.block, RV_FMV_X_D, reg(RV_A0), reg(TF(11)));
	add2(fx.block, RV_FMV_W_X, reg(RV_FA0), reg(TX_A1));
	add2(fx.block, RV_FMV_D_X, reg(RV_FA0), reg(TX_A1));
	expect_text("floating forms", &fx, expected);

	/* The text assembles, and the decoder reads the registers back, the rounding mode of the conversion to an integer being part of the instruction. */
	if (assemble_body("floating forms", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 4 * 40);
		check_decoded(section, 0, "fsgnj.s", 10, 11, 11);
		check_decoded(section, 3, "fsgnjn.d", 31, 17, 17);
		check_decoded(section, 26, "fcvt.l.d", 10, 11, -1);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);
}

/* Appends count instructions of four bytes that do nothing much to a block. */
static void
add_fillers(
	struct cg_block *block,
	unsigned count)
{
	unsigned number;

	/* Each is an addition of one to a register. */
	for (number = 0;
	     number < count;
	     number++)
		add3(block, RV_ADDI, reg(TX_A2), reg(TX_A2), imm(1));
}

/* Appends the text of count fillers to an expected text. */
static void
expect_fillers(
	struct zc_buf *expected,
	unsigned count)
{
	unsigned number;

	/* The same line each time. */
	for (number = 0;
	     number < count;
	     number++)
		zc_buf_puts(expected, "\taddi\ta2, a2, 1\n");
}

/*
 * Writes a function of three blocks and checks the text of its branch.
 *
 * Block 0 holds the branch to block 2 and block 1 holds count fillers; block 2 returns.  The branch is lengthened when the text says so.
 */
static void
check_forward_branch(
	const char *name,
	unsigned count,
	int lengthened)
{
	struct fixture fx;
	struct cg_block *block;
	struct zc_buf expected;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	size_t expected_length;

	/* The function. */
	fixture_open(&fx);
	add4(fx.block, RV_BCC, imm(RV_CC_EQ), reg(RV_A0), reg(TX_A1), cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add_fillers(block, count);
	block = cg_block_new(&fx.func);
	add_return(block);

	/* The text the rules give. */
	zc_buf_init(&expected);
	zc_buf_puts(&expected, ".L@F.0:\n");
	if (lengthened)
		zc_buf_puts(&expected, "\tbne\ta0, a1, .+8\n\tj\t.L@F.2\n");
	else
		zc_buf_puts(&expected, "\tbeq\ta0, a1, .L@F.2\n");

	zc_buf_puts(&expected, ".L@F.1:\n");
	expect_fillers(&expected, count);
	zc_buf_puts(&expected, ".L@F.2:\n\tret\n");
	zc_buf_putc(&expected, 0);
	expect_buffer(name, &fx, &expected);
	zc_buf_free(&expected);

	/* The assembler accepts it, and the size is the count of the bytes. */
	if (assemble_body(name, &fx, &obj)) {
		section = text_section(&obj);
		expected_length = (size_t)(lengthened ? 8 : 4) + 4 * (size_t)count + 4;
		CHECK_U64(section->data.length, expected_length);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);
}

/*
 * Writes a function whose last block branches back to its first and checks the text.
 *
 * Block 0 holds count fillers, block 1 the branch to block 0 and block 2 returns.
 */
static void
check_backward_branch(
	const char *name,
	unsigned count,
	int lengthened)
{
	struct fixture fx;
	struct cg_block *block;
	struct zc_buf expected;
	struct zc_obj obj;

	/* The function. */
	fixture_open(&fx);
	add_fillers(fx.block, count);
	block = cg_block_new(&fx.func);
	add4(block, RV_BCC, imm(RV_CC_LTU), reg(RV_A0), reg(TX_A1), cg_opd_block(0));
	block = cg_block_new(&fx.func);
	add_return(block);

	/* The text the rules give: bltu inverts to bgeu. */
	zc_buf_init(&expected);
	zc_buf_puts(&expected, ".L@F.0:\n");
	expect_fillers(&expected, count);
	zc_buf_puts(&expected, ".L@F.1:\n");
	if (lengthened)
		zc_buf_puts(&expected, "\tbgeu\ta0, a1, .+8\n\tj\t.L@F.0\n");
	else
		zc_buf_puts(&expected, "\tbltu\ta0, a1, .L@F.0\n");

	zc_buf_puts(&expected, ".L@F.2:\n\tret\n");
	zc_buf_putc(&expected, 0);
	expect_buffer(name, &fx, &expected);
	zc_buf_free(&expected);

	/* The assembler accepts it. */
	if (assemble_body(name, &fx, &obj))
		zc_obj_free(&obj);

	fixture_close(&fx);
}

/*
 * Lays out the frame of a function of three blocks under the placement pass and checks the text.
 *
 * Block 0 branches on equality to block 1 and jumps to block 2; block 1 holds count fillers and returns; block 2 returns.  The frame layout turns the branch into one on inequality to block 2 and drops the jump to block 1.  The branch is lengthened when the text says so, back into the branch on equality over a jump to block 2.
 */
static void
check_placed_branch(
	const char *name,
	unsigned count,
	int lengthened)
{
	static const char prologue[] = "\taddi\tsp, sp, -16\n\tsd\tra, 8(sp)\n\tsd\ts0, 0(sp)\n\taddi\ts0, sp, 16\n";
	static const char epilogue[] = "\taddi\tsp, s0, -16\n\tld\tra, 8(sp)\n\tld\ts0, 0(sp)\n\taddi\tsp, sp, 16\n\tret\n";
	struct fixture fx;
	struct cg_block *block;
	struct zc_buf expected;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	size_t expected_length;

	/* The function. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_PLACE;
	add4(fx.block, RV_BCC, imm(RV_CC_EQ), reg(RV_A0), reg(TX_A1), cg_opd_block(1));
	add1(fx.block, RV_J, cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add_fillers(block, count);
	add_return(block);
	block = cg_block_new(&fx.func);
	add_return(block);
	rv_finish_frame(&fx.func);

	/* The text the rules give. */
	zc_buf_init(&expected);
	zc_buf_puts(&expected, ".L@F.0:\n");
	zc_buf_puts(&expected, prologue);
	if (lengthened)
		zc_buf_puts(&expected, "\tbeq\ta0, a1, .+8\n\tj\t.L@F.2\n");
	else
		zc_buf_puts(&expected, "\tbne\ta0, a1, .L@F.2\n");

	zc_buf_puts(&expected, ".L@F.1:\n");
	expect_fillers(&expected, count);
	zc_buf_puts(&expected, epilogue);
	zc_buf_puts(&expected, ".L@F.2:\n");
	zc_buf_puts(&expected, epilogue);
	zc_buf_putc(&expected, 0);
	expect_buffer(name, &fx, &expected);
	zc_buf_free(&expected);

	/* The assembler accepts it: the prologue of 4 words, the branch (and its jump), the fillers, and two epilogues of 5 words. */
	if (assemble_body(name, &fx, &obj)) {
		section = text_section(&obj);
		expected_length = 4 * (4 + (size_t)(lengthened ? 2 : 1) + (size_t)count + 5 + 5);
		CHECK_U64(section->data.length, expected_length);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);
}

/* Checks that the branch distances are counted on the targets the frame layout chose. */
static void
test_rv_emit_placed_branch(void)
{
	/* A target within reach is one inverted branch. */
	check_placed_branch("placed near", 10, 0);

	/* A target beyond 4 KB is the branch of the source condition over a jump to the far block. */
	check_placed_branch("placed far", 1030, 1);
}

/* Builds a function whose jump over count sequences of sixteen bytes is written to a buffer; the function is left open for the caller. */
static void
build_far_jump(
	struct fixture *fx,
	uint32_t count)
{
	struct cg_block *block;
	uint32_t number;

	/* A jump over the middle block to the last one. */
	fixture_open(fx);
	add1(fx->block, RV_J, cg_opd_block(2));
	block = cg_block_new(&fx->func);
	for (number = 0;
	     number < count;
	     number++)
		add1(block, RV_TLS_GD, cg_opd_sym(fx->data_symbol + 1, 0, CG_REF_TLS_GD));

	block = cg_block_new(&fx->func);
	add_return(block);
}

/* The body of a case that must stop: a function whose jump is beyond the reach of a jump. */
static void
stop_far_jump(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* 65535 sequences of sixteen bytes and the jump itself: one word past the farthest the reach allows. */
	build_far_jump(&fx, 65535);
	write_body(&fx, &actual);
}

/* Checks the branches of a function that is long: a branch beyond the reach of its 12-bit offset becomes an inverted branch over a jump. */
static void
test_rv_emit_long_branch(void)
{
	static const unsigned conditions[6] = { RV_CC_EQ, RV_CC_NE, RV_CC_LT, RV_CC_GE, RV_CC_LTU, RV_CC_GEU };
	static const char *const direct[6] = { "beq", "bne", "blt", "bge", "bltu", "bgeu" };
	static const char *const inverse[6] = { "bne", "beq", "bge", "blt", "bgeu", "bltu" };
	struct fixture fx;
	struct cg_block *block;
	struct zc_buf expected;
	struct zc_buf actual;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	char line[80];
	char far_head[96];
	unsigned position;

	/* 4000 bytes between the branch and its target: one instruction. */
	check_forward_branch("4000 bytes", 1000, 0);

	/* 4100 bytes: the inverted branch over a jump. */
	check_forward_branch("4100 bytes", 1025, 1);

	/*
	 * The boundary of the forward reach.  The target is 4 + 4n bytes after the branch: 4076 bytes is the farthest that is kept
	 * (4095 less the margin of 16, rounded down to a word), and 4080 is lengthened.
	 */
	check_forward_branch("4076 bytes forward", 1018, 0);
	check_forward_branch("4080 bytes forward", 1019, 1);
	check_forward_branch("4084 bytes forward", 1020, 1);

	/* The boundary of the backward reach: the target is 4n bytes before the branch; -4080 (4096 less the margin) is kept and -4084 is lengthened. */
	check_backward_branch("4080 bytes back", 1020, 0);
	check_backward_branch("4084 bytes back", 1021, 1);
	check_backward_branch("short back", 10, 0);

	/*
	 * Lengthening one branch moves the others.  P (block 0) reaches block 2 over 8 + 4 * 1017 = 4076 bytes while Q is one word, so it is kept;
	 * Q (the end of block 1) reaches block 3 over 4 + 4 * 1019 = 4080 bytes and is lengthened, which makes P's distance 4080.  P is lengthened too.
	 */
	fixture_open(&fx);
	add4(fx.block, RV_BCC, imm(RV_CC_EQ), reg(RV_A0), reg(TX_A1), cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add_fillers(block, 1017);
	add4(block, RV_BCC, imm(RV_CC_GE), reg(TX_A2), reg(TX_A3), cg_opd_block(3));
	block = cg_block_new(&fx.func);
	add_fillers(block, 1019);
	block = cg_block_new(&fx.func);
	add_return(block);
	zc_buf_init(&expected);
	zc_buf_puts(&expected, ".L@F.0:\n\tbne\ta0, a1, .+8\n\tj\t.L@F.2\n");
	zc_buf_puts(&expected, ".L@F.1:\n");
	expect_fillers(&expected, 1017);
	zc_buf_puts(&expected, "\tblt\ta2, a3, .+8\n\tj\t.L@F.3\n");
	zc_buf_puts(&expected, ".L@F.2:\n");
	expect_fillers(&expected, 1019);
	zc_buf_puts(&expected, ".L@F.3:\n\tret\n");
	zc_buf_putc(&expected, 0);
	expect_buffer("cascade", &fx, &expected);
	zc_buf_free(&expected);
	if (assemble_body("cascade", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 4 * (2 + 1017 + 2 + 1019 + 1));
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/*
	 * A lengthened branch counts as three words in the distance of the branches that cross it.
	 * P reaches block 2 over 8 + 4 * 1016 = 4072 bytes with Q one word, 4076 with Q two words (kept), and would be 4080 if Q counted three words more.
	 */
	fixture_open(&fx);
	add4(fx.block, RV_BCC, imm(RV_CC_EQ), reg(RV_A0), reg(TX_A1), cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add_fillers(block, 1016);
	add4(block, RV_BCC, imm(RV_CC_GE), reg(TX_A2), reg(TX_A3), cg_opd_block(3));
	block = cg_block_new(&fx.func);
	add_fillers(block, 1019);
	block = cg_block_new(&fx.func);
	add_return(block);
	zc_buf_init(&expected);
	zc_buf_puts(&expected, ".L@F.0:\n\tbeq\ta0, a1, .L@F.2\n");
	zc_buf_puts(&expected, ".L@F.1:\n");
	expect_fillers(&expected, 1016);
	zc_buf_puts(&expected, "\tblt\ta2, a3, .+8\n\tj\t.L@F.3\n");
	zc_buf_puts(&expected, ".L@F.2:\n");
	expect_fillers(&expected, 1019);
	zc_buf_puts(&expected, ".L@F.3:\n\tret\n");
	zc_buf_putc(&expected, 0);
	expect_buffer("cascade stays short", &fx, &expected);
	zc_buf_free(&expected);
	if (assemble_body("cascade stays short", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 4 * (1 + 1016 + 2 + 1019 + 1));
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/* All six conditions invert: beq with bne, blt with bge, bltu with bgeu. */
	for (position = 0;
	     position < 6;
	     position++) {
		fixture_open(&fx);
		add4(fx.block, RV_BCC, imm((int64_t)conditions[position]), reg(TX_A4), reg(TX_A5), cg_opd_block(2));
		block = cg_block_new(&fx.func);
		add_fillers(block, 1030);
		block = cg_block_new(&fx.func);
		add_return(block);
		zc_buf_init(&expected);
		sprintf(line, ".L@F.0:\n\t%s\ta4, a5, .+8\n\tj\t.L@F.2\n.L@F.1:\n", inverse[position]);
		zc_buf_puts(&expected, line);
		expect_fillers(&expected, 1030);
		zc_buf_puts(&expected, ".L@F.2:\n\tret\n");
		zc_buf_putc(&expected, 0);
		expect_buffer(inverse[position], &fx, &expected);
		zc_buf_free(&expected);
		fixture_close(&fx);

		/* The same branch within reach is the instruction itself. */
		fixture_open(&fx);
		add4(fx.block, RV_BCC, imm((int64_t)conditions[position]), reg(TX_A4), reg(TX_A5), cg_opd_block(1));
		block = cg_block_new(&fx.func);
		add_return(block);
		zc_buf_init(&expected);
		sprintf(line, ".L@F.0:\n\t%s\ta4, a5, .L@F.1\n.L@F.1:\n\tret\n", direct[position]);
		zc_buf_puts(&expected, line);
		zc_buf_putc(&expected, 0);
		expect_buffer(direct[position], &fx, &expected);
		zc_buf_free(&expected);
		fixture_close(&fx);
	}

	/* A jump 4 + 16 * 65534 bytes ahead is within the reach of a jump (1 MiB less the margin) and is written as it is. */
	build_far_jump(&fx, 65534);
	write_body(&fx, &actual);
	sprintf(far_head, ".L%u.0:\n\tj\t.L%u.2\n.L%u.1:\n", (unsigned)fx.function_symbol, (unsigned)fx.function_symbol, (unsigned)fx.function_symbol);
	CHECK(strncmp((const char *)actual.data, far_head, strlen(far_head)) == 0);
	zc_buf_free(&actual);
	fixture_close(&fx);

	/* One more sequence and the jump cannot reach: the writer stops. */
	expect_stop("jump beyond a megabyte", stop_far_jump);
}

/* Checks the forms of the atomic and thread-local instructions, the fences, and the compare-and-swap loop. */
static void
test_rv_emit_c17_forms(void)
{
	static const char *const atomics[] = {
		".L@F.0:",
		"\tlr.d.aq\ta0, (a1)",
		"\tlr.w\ta0, (a1)",
		"\tlr.w.rl\ta2, (a3)",
		"\tlr.d.aqrl\ta0, (t0)",
		"\tsc.d.rl\ta0, a2, (a1)",
		"\tsc.w\ta0, a2, (a1)",
		"\tsc.w.aqrl\ta4, a5, (a6)",
		"\tamoadd.d.aqrl\ta0, a2, (a1)",
		"\tamoadd.w\ta0, a2, (a1)",
		"\tamoswap.w.aq\ta0, a2, (a1)",
		"\tamoswap.d\ta0, a2, (a1)",
		"\tamoxor.d.aq\ta0, a2, (a1)",
		"\tamoor.w.rl\ta0, a2, (a1)",
		"\tamoand.d\ta0, a2, (a1)",
		NULL
	};
	static const char *const fences[] = {
		".L@F.0:",
		"\tfence\tr,rw",
		"\tfence\trw,w",
		"\tfence\trw,rw",
		"\tfence\tiorw,iorw",
		"\tfence\tw,r",
		"\tfence\ti,o",
		"\tfence.tso",
		NULL
	};
	static const char *const swaps[] = {
		".L@F.0:",
		".L@F.c0:",
		"\tlr.d.aqrl\ta0, (a1)",
		"\tbne\ta0, a2, .L@F.c1",
		"\tsc.d.rl\tt4, a3, (a1)",
		"\tbnez\tt4, .L@F.c0",
		".L@F.c1:",
		".L@F.p2:",
		"\tauipc\ta5, %pcrel_hi(g)",
		"\taddi\ta5, a5, %pcrel_lo(.L@F.p2)",
		".L@F.c3:",
		"\tlr.w.aqrl\ta4, (a5)",
		"\tbne\ta4, a6, .L@F.c4",
		"\tsc.w.rl\tt4, a7, (a5)",
		"\tbnez\tt4, .L@F.c3",
		".L@F.c4:",
		NULL
	};
	static const char *const thread_local[] = {
		".L@F.0:",
		"\tlui\ta0, %tprel_hi(g)",
		"\tadd\ta0, a0, tp, %tprel_add(g)",
		"\taddi\ta0, a0, %tprel_lo(g)",
		".L@F.p0:",
		"\tauipc\ta1, %tls_ie_pcrel_hi(g)",
		"\tld\ta1, %pcrel_lo(.L@F.p0)(a1)",
		"\tadd\ta1, a1, tp",
		".L@F.p1:",
		"\tauipc\ta0, %tls_gd_pcrel_hi(g)",
		"\taddi\ta0, a0, %pcrel_lo(.L@F.p1)",
		"\tcall\t__tls_get_addr@plt",
		"\tlui\ta2, %tprel_hi(g+16)",
		"\tadd\ta2, a2, tp, %tprel_add(g+16)",
		"\taddi\ta2, a2, %tprel_lo(g+16)",
		NULL
	};
	struct fixture fx;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	unsigned wide;
	unsigned acquire;
	unsigned release;
	unsigned all_sets;
	unsigned read_write;

	/* The load-reserved, store-conditional and memory operations: the width, the ordering bits and the funct5 field name the mnemonic. */
	wide = RV_ATOMIC_WIDE;
	acquire = RV_ATOMIC_AQ;
	release = RV_ATOMIC_RL;
	fixture_open(&fx);
	add3(fx.block, RV_LR, reg(RV_A0), reg(TX_A1), imm(wide | acquire));
	add3(fx.block, RV_LR, reg(RV_A0), reg(TX_A1), imm(0));
	add3(fx.block, RV_LR, reg(TX_A2), reg(TX_A3), imm(release));
	add3(fx.block, RV_LR, reg(RV_A0), reg(RV_T0), imm(wide | acquire | release));
	add4(fx.block, RV_SC, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(wide | release));
	add4(fx.block, RV_SC, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(0));
	add4(fx.block, RV_SC, reg(TX_A4), reg(TX_A6), reg(TX_A5), imm(acquire | release));
	add4(fx.block, RV_AMO, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(wide | acquire | release | (RV_AMO_ADD << RV_ATOMIC_FUNCT5_SHIFT)));
	add4(fx.block, RV_AMO, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(RV_AMO_ADD << RV_ATOMIC_FUNCT5_SHIFT));
	add4(fx.block, RV_AMO, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(acquire | (RV_AMO_SWAP << RV_ATOMIC_FUNCT5_SHIFT)));
	add4(fx.block, RV_AMO, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(wide | (RV_AMO_SWAP << RV_ATOMIC_FUNCT5_SHIFT)));
	add4(fx.block, RV_AMO, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(wide | acquire | (RV_AMO_XOR << RV_ATOMIC_FUNCT5_SHIFT)));
	add4(fx.block, RV_AMO, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(release | (RV_AMO_OR << RV_ATOMIC_FUNCT5_SHIFT)));
	add4(fx.block, RV_AMO, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(wide | (RV_AMO_AND << RV_ATOMIC_FUNCT5_SHIFT)));
	expect_text("atomics", &fx, atomics);

	/* The text assembles, and the words read back with the registers: lr.d.aq a0, (a1) is rd 10, rs1 11. */
	if (assemble_body("atomics", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 4 * 14);
		check_decoded(section, 0, "lr.d.aq", 10, 11, -1);
		check_decoded(section, 1, "lr.w", 10, 11, -1);
		check_decoded(section, 4, "sc.d.rl", 10, 12, 11);
		check_decoded(section, 7, "amoadd.d.aqrl", 10, 12, 11);
		check_decoded(section, 9, "amoswap.w.aq", 10, 12, 11);
		check_decoded(section, 13, "amoand.d", 10, 12, 11);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/* The fences: the sets in the order i, o, r, w; the total store order form is its own instruction. */
	read_write = RV_FENCE_R | RV_FENCE_W;
	all_sets = RV_FENCE_I | RV_FENCE_O | RV_FENCE_R | RV_FENCE_W;
	fixture_open(&fx);
	add1(fx.block, RV_FENCE, imm((int64_t)((RV_FENCE_R << RV_FENCE_PRED_SHIFT) | read_write)));
	add1(fx.block, RV_FENCE, imm((int64_t)((read_write << RV_FENCE_PRED_SHIFT) | RV_FENCE_W)));
	add1(fx.block, RV_FENCE, imm((int64_t)((read_write << RV_FENCE_PRED_SHIFT) | read_write)));
	add1(fx.block, RV_FENCE, imm((int64_t)((all_sets << RV_FENCE_PRED_SHIFT) | all_sets)));
	add1(fx.block, RV_FENCE, imm((int64_t)((RV_FENCE_W << RV_FENCE_PRED_SHIFT) | RV_FENCE_R)));
	add1(fx.block, RV_FENCE, imm((int64_t)((RV_FENCE_I << RV_FENCE_PRED_SHIFT) | RV_FENCE_O)));
	add1(fx.block, RV_FENCE, imm((int64_t)((RV_FENCE_FM_TSO << RV_FENCE_FM_SHIFT) | (read_write << RV_FENCE_PRED_SHIFT) | read_write)));
	expect_text("fences", &fx, fences);

	/* The words: fence r,rw is fm 0, pred 0010, succ 0011 (0x0230000F); fence.tso is fm 1000, rw, rw (0x8330000F). */
	if (assemble_body("fences", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 28);
		CHECK_U64(word_at(section, 0), 0x0230000FUL);
		CHECK_U64(word_at(section, 2), 0x0330000FUL);
		CHECK_U64(word_at(section, 3), 0x0FF0000FUL);
		CHECK_U64(word_at(section, 6), 0x8330000FUL);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/* The compare-and-swap loop of a doubleword and of a word, with a pair of addresses between that shares the label numbers. */
	fixture_open(&fx);
	add4(fx.block, RV_CAS, cg_opd_reg(RV_A0, 8), reg(TX_A1), reg(TX_A2), reg(TX_A3));
	add2(fx.block, RV_LA, reg(TX_A5), cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_PCREL));
	add4(fx.block, RV_CAS, cg_opd_reg(TX_A4, 4), reg(TX_A5), reg(TX_A6), reg(TX_A7));
	expect_text("compare and swap", &fx, swaps);

	/* The text assembles to 4 + 2 + 4 words; the loop's branches reach their labels, and the registers read back. */
	if (assemble_body("compare and swap", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 4 * 10);
		check_decoded(section, 0, "lr.d.aqrl", 10, 11, -1);
		check_decoded(section, 1, "bne", 10, 12, -1);
		check_decoded(section, 2, "sc.d.rl", 29, 13, 11);
		check_decoded(section, 3, "bne", 29, 0, -1);
		check_decoded(section, 6, "lr.w.aqrl", 14, 15, -1);
		check_decoded(section, 8, "sc.w.rl", 29, 17, 15);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/* The three thread-local sequences and the addend of a local-exec reference. */
	fixture_open(&fx);
	add2(fx.block, RV_TLS_LE, reg(RV_A0), cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_TLS_LE));
	add2(fx.block, RV_TLS_IE, reg(TX_A1), cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_TLS_IE));
	add1(fx.block, RV_TLS_GD, cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_TLS_GD));
	add2(fx.block, RV_TLS_LE, reg(TX_A2), cg_opd_sym(fx.data_symbol + 1, 16, CG_REF_TLS_LE));
	expect_text("thread-local", &fx, thread_local);

	/* The text assembles to 3 + 3 + 4 + 3 words. */
	if (assemble_body("thread-local", &fx, &obj)) {
		section = text_section(&obj);
		CHECK_U64(section->data.length, 4 * 13);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);
}

/* Appends a sub-word atomic pseudo-instruction on t0 (width size), t1 and t2; a read-modify-write has a fourth operand that holds the immediate. */
static void
add_subword(
	struct cg_block *block,
	unsigned size,
	int compare,
	int64_t immediate)
{
	/* A compare and exchange has three operands and a read-modify-write four. */
	if (compare)
		add3(block, RV_ATOMIC_SUBWORD, cg_opd_reg(RV_T0, size), reg(TX_T1), reg(TX_T2));
	else
		add4(block, RV_ATOMIC_SUBWORD, cg_opd_reg(RV_T0, size), reg(TX_T1), reg(TX_T2), imm(immediate));
}

/* Checks that the words of a section are the expected ones, from the first. */
static void
check_words(
	const struct zc_obj_section *section,
	const unsigned long *words,
	unsigned count)
{
	unsigned number;

	/* The section is exactly as long as the expected words. */
	CHECK_U64(section->data.length, (uint64_t)count * 4);

	/* Each word is compared with the hand-derived one. */
	for (number = 0;
	     number < count;
	     number++) {
		if (number < section->data.length / 4)
			CHECK_U64(word_at(section, number), words[number]);
	}
}

/*
 * Checks the loops of the sub-word atomics: the text, the words and the length of each form.
 *
 * The words are written from the formats of the instruction set manual (I form: imm[11:0] << 20 | rs1 << 15 | funct3 << 12
 * | rd << 7 | opcode; R form: funct7 << 25 | rs2 << 20 | rs1 << 15 | funct3 << 12 | rd << 7 | 0x33; U form: imm << 12 | rd << 7 |
 * 0x37; B form with the offset bits spread; AMO form: funct5 << 27 | aq << 26 | rl << 25 | rs2 << 20 | rs1 << 15 | 2 << 12 | rd << 7 |
 * 0x2F), with t0 = x5, t1 = x6, t2 = x7, t4 = x29, t5 = x30, t6 = x31.
 */
static void
test_rv_emit_atomic_subword(void)
{
	static const char *const byte_add[] = {
		".L@F.0:",
		"\tandi\tt6, t1, 3",
		"\tslli\tt6, t6, 3",
		"\tandi\tt1, t1, -4",
		"\taddi\tt5, zero, 255",
		"\tsll\tt5, t5, t6",
		"\tsll\tt2, t2, t6",
		".L@F.c0:",
		"\tlr.w\tt0, (t1)",
		"\tadd\tt6, t0, t2",
		"\txor\tt6, t6, t0",
		"\tand\tt6, t6, t5",
		"\txor\tt6, t6, t0",
		"\tsc.w\tt6, t6, (t1)",
		"\tbnez\tt6, .L@F.c0",
		NULL
	};
	static const unsigned long byte_add_words[13] = {
		0x00337F93UL, 0x003F9F93UL, 0xFFC37313UL, 0x0FF00F13UL, 0x01FF1F33UL, 0x01F393B3UL,
		0x100322AFUL, 0x00728FB3UL, 0x005FCFB3UL, 0x01EFFFB3UL, 0x005FCFB3UL, 0x19F32FAFUL, 0xFE0F94E3UL
	};
	static const unsigned long byte_add_seq_cst_words[13] = {
		0x00337F93UL, 0x003F9F93UL, 0xFFC37313UL, 0x0FF00F13UL, 0x01FF1F33UL, 0x01F393B3UL,
		0x160322AFUL, 0x00728FB3UL, 0x005FCFB3UL, 0x01EFFFB3UL, 0x005FCFB3UL, 0x1BF32FAFUL, 0xFE0F94E3UL
	};
	static const unsigned long halfword_add_release_words[14] = {
		0x00337F93UL, 0x003F9F93UL, 0xFFC37313UL, 0x00010F37UL, 0xFFFF0F13UL, 0x01FF1F33UL, 0x01F393B3UL,
		0x100322AFUL, 0x00728FB3UL, 0x005FCFB3UL, 0x01EFFFB3UL, 0x005FCFB3UL, 0x1BF32FAFUL, 0xFE0F94E3UL
	};
	static const char *const halfword_compare[] = {
		".L@F.0:",
		"\tandi\tt6, t1, 3",
		"\tslli\tt6, t6, 3",
		"\tandi\tt1, t1, -4",
		"\tlui\tt5, 16",
		"\taddi\tt5, t5, -1",
		"\tsll\tt5, t5, t6",
		"\tsll\tt2, t2, t6",
		"\tsll\tt4, t0, t6",
		".L@F.c0:",
		"\tlr.w.aqrl\tt0, (t1)",
		"\txor\tt6, t0, t4",
		"\tand\tt6, t6, t5",
		"\tbnez\tt6, .L@F.c1",
		"\txor\tt6, t0, t2",
		"\tand\tt6, t6, t5",
		"\txor\tt6, t6, t0",
		"\tsc.w.rl\tt6, t6, (t1)",
		"\tbnez\tt6, .L@F.c0",
		".L@F.c1:",
		NULL
	};
	static const unsigned long halfword_compare_words[17] = {
		0x00337F93UL, 0x003F9F93UL, 0xFFC37313UL, 0x00010F37UL, 0xFFFF0F13UL, 0x01FF1F33UL, 0x01F393B3UL,
		0x01F29EB3UL,
		0x160322AFUL, 0x01D2CFB3UL, 0x01EFFFB3UL, 0x000F9C63UL, 0x0072CFB3UL, 0x01EFFFB3UL, 0x005FCFB3UL, 0x1BF32FAFUL, 0xFE0F90E3UL
	};
	static const char *const byte_swap[] = {
		".L@F.0:",
		"\tandi\tt6, t1, 3",
		"\tslli\tt6, t6, 3",
		"\tandi\tt1, t1, -4",
		"\taddi\tt5, zero, 255",
		"\tsll\tt5, t5, t6",
		"\tsll\tt2, t2, t6",
		".L@F.c0:",
		"\tlr.w.aq\tt0, (t1)",
		"\txor\tt6, t0, t2",
		"\tand\tt6, t6, t5",
		"\txor\tt6, t6, t0",
		"\tsc.w\tt6, t6, (t1)",
		"\tbnez\tt6, .L@F.c0",
		NULL
	};
	static const unsigned long byte_swap_words[12] = {
		0x00337F93UL, 0x003F9F93UL, 0xFFC37313UL, 0x0FF00F13UL, 0x01FF1F33UL, 0x01F393B3UL,
		0x140322AFUL, 0x0072CFB3UL, 0x01EFFFB3UL, 0x005FCFB3UL, 0x19F32FAFUL, 0xFE0F96E3UL
	};
	/* The label numbers are shared with the other forms: a swap loop makes c0, a pair of addresses p1, a compare and exchange c2 and c3. */
	static const char *const shared_labels[] = {
		".L@F.0:",
		"\tandi\tt6, t1, 3",
		"\tslli\tt6, t6, 3",
		"\tandi\tt1, t1, -4",
		"\taddi\tt5, zero, 255",
		"\tsll\tt5, t5, t6",
		"\tsll\tt2, t2, t6",
		".L@F.c0:",
		"\tlr.w.aq\tt0, (t1)",
		"\txor\tt6, t0, t2",
		"\tand\tt6, t6, t5",
		"\txor\tt6, t6, t0",
		"\tsc.w\tt6, t6, (t1)",
		"\tbnez\tt6, .L@F.c0",
		".L@F.p1:",
		"\tauipc\ta5, %pcrel_hi(g)",
		"\taddi\ta5, a5, %pcrel_lo(.L@F.p1)",
		"\tandi\tt6, t1, 3",
		"\tslli\tt6, t6, 3",
		"\tandi\tt1, t1, -4",
		"\taddi\tt5, zero, 255",
		"\tsll\tt5, t5, t6",
		"\tsll\tt2, t2, t6",
		"\tsll\tt4, t0, t6",
		".L@F.c2:",
		"\tlr.w.aqrl\tt0, (t1)",
		"\txor\tt6, t0, t4",
		"\tand\tt6, t6, t5",
		"\tbnez\tt6, .L@F.c3",
		"\txor\tt6, t0, t2",
		"\tand\tt6, t6, t5",
		"\txor\tt6, t6, t0",
		"\tsc.w.rl\tt6, t6, (t1)",
		"\tbnez\tt6, .L@F.c2",
		".L@F.c3:",
		NULL
	};
	struct fixture fx;
	struct zc_obj obj;
	int64_t add_kind;
	int64_t swap_kind;

	add_kind = (int64_t)(RV_AMO_ADD << RV_ATOMIC_FUNCT5_SHIFT);
	swap_kind = (int64_t)(RV_AMO_SWAP << RV_ATOMIC_FUNCT5_SHIFT);

	/* A byte add without ordering: 13 words, with the loop of seven instructions. */
	fixture_open(&fx);
	add_subword(fx.block, 1, 0, add_kind);
	expect_text("byte add", &fx, byte_add);
	if (assemble_body("byte add", &fx, &obj)) {
		check_words(text_section(&obj), byte_add_words, 13);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/* A byte add with both ordering bits: the load-reserved carries aq and rl and the store-conditional rl. */
	fixture_open(&fx);
	add_subword(fx.block, 1, 0, add_kind | (int64_t)(RV_ATOMIC_AQ | RV_ATOMIC_RL));
	if (assemble_body("byte add seq_cst", &fx, &obj)) {
		check_words(text_section(&obj), byte_add_seq_cst_words, 13);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/* A halfword add with the release bit: lui and addi make the mask, and only the store-conditional has rl. */
	fixture_open(&fx);
	add_subword(fx.block, 2, 0, add_kind | (int64_t)RV_ATOMIC_RL);
	if (assemble_body("halfword add release", &fx, &obj)) {
		check_words(text_section(&obj), halfword_add_release_words, 14);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/* A halfword compare and exchange: 17 words, with the shifted expected value in t4 and the forward branch out of the loop. */
	fixture_open(&fx);
	add_subword(fx.block, 2, 1, 0);
	expect_text("halfword compare", &fx, halfword_compare);
	if (assemble_body("halfword compare", &fx, &obj)) {
		check_words(text_section(&obj), halfword_compare_words, 17);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/* A byte exchange with the acquire bit: 12 words. */
	fixture_open(&fx);
	add_subword(fx.block, 1, 0, swap_kind | (int64_t)RV_ATOMIC_AQ);
	expect_text("byte exchange", &fx, byte_swap);
	if (assemble_body("byte exchange", &fx, &obj)) {
		check_words(text_section(&obj), byte_swap_words, 12);
		zc_obj_free(&obj);
	}

	fixture_close(&fx);

	/* The label numbers are counted with the other forms that make labels. */
	fixture_open(&fx);
	add_subword(fx.block, 1, 0, swap_kind | (int64_t)RV_ATOMIC_AQ);
	add2(fx.block, RV_LA, reg(TX_A5), cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_PCREL));
	add_subword(fx.block, 1, 1, 0);
	expect_text("shared label numbers", &fx, shared_labels);
	fixture_close(&fx);
}

/* Checks the lengths in bytes of the instructions: four for a machine instruction, and the count of the expanded forms. */
static void
test_rv_emit_lengths(void)
{
	struct cg_inst inst;
	uint32_t opcode;
	unsigned expected;

	/* Every opcode but the sub-word atomic, which needs operands and is checked below: the lengths of the manual's counts of words. */
	for (opcode = RV_MV;
	     opcode < RV_OP_LIMIT;
	     opcode++) {
		if (opcode == RV_ATOMIC_SUBWORD || opcode == RV_ASM)
			continue;

		memset(&inst, 0, sizeof(inst));
		inst.opcode = opcode;
		inst.operand_count = 2;
		inst.op[0] = reg(RV_A0);
		inst.op[1] = imm(0);

		expected = 4;
		if (opcode == RV_LA || opcode == RV_CALL)
			expected = 8;
		else if (opcode == RV_JMP_TABLE)
			expected = 28;
		else if (opcode == RV_CAS || opcode == RV_TLS_GD)
			expected = 16;
		else if (opcode == RV_TLS_LE || opcode == RV_TLS_IE)
			expected = 12;

		CHECK_U64(rv_inst_length(&inst), expected);
	}

	/* The sub-word atomics: the front of six instructions (seven for a halfword), the loop of seven, six or nine, and one more for the shifted expected value of a compare and exchange. */
	for (opcode = 0;
	     opcode < 6;
	     opcode++) {
		memset(&inst, 0, sizeof(inst));
		inst.opcode = RV_ATOMIC_SUBWORD;
		inst.operand_count = 4;
		inst.op[0] = cg_opd_reg(RV_T0, 1 + opcode % 2);
		inst.op[1] = reg(TX_T1);
		inst.op[2] = reg(TX_T2);
		inst.op[3] = imm(0);
		expected = 0;
		if (opcode < 2) {
			/* Add: 13 and 14 instructions. */
			expected = 52 + 4 * (opcode % 2);
		} else if (opcode < 4) {
			/* Exchange: 12 and 13. */
			inst.op[3] = imm(RV_AMO_SWAP << RV_ATOMIC_FUNCT5_SHIFT);
			expected = 48 + 4 * (opcode % 2);
		} else {
			/* Compare and exchange: 16 and 17, with three operands. */
			inst.operand_count = 3;
			expected = 64 + 4 * (opcode % 2);
		}

		CHECK_U64(rv_inst_length(&inst), expected);
	}

	/* A constant takes one instruction for each step: 0 is one, 2048 is two, 0x100000001 is three. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_LI;
	inst.operand_count = 2;
	inst.op[0] = reg(RV_A0);
	inst.op[1] = imm(0);
	CHECK_U64(rv_inst_length(&inst), 4);
	inst.op[1] = imm(2048);
	CHECK_U64(rv_inst_length(&inst), 8);
	inst.op[1] = imm(0x100000000L);
	CHECK_U64(rv_inst_length(&inst), 8);
	inst.op[1] = imm(0x100000001L);
	CHECK_U64(rv_inst_length(&inst), 12);
}

/* Checks the text of an inline assembly statement: what the operands and the escapes become, the end of the line, and the length the branch layout counts. */
static void
test_rv_emit_asm(void)
{
	static const struct cg_asm_operand operands[] = {
		{ CG_ASM_REG, RV_T0, 8, 0 },
		{ CG_ASM_REG, RV_A0, 4, 0 },
		{ CG_ASM_MEM, TX_T1, 8, 0 },
		{ CG_ASM_IMM, CG_REG_NONE, 0, -40 },
		{ CG_ASM_REG, RV_F10, 8, 0 }
	};
	struct text_case {
		const char *name;
		const char *text;
		int is_basic;
		const char *expected;
		unsigned length;
	};
	static const struct text_case cases[] = {
		{ "register", "mv %0, %1", 0, "\tmv t0, a0\n", 32 },
		{ "memory", "ld %0, %2", 0, "\tld t0, 0(t1)\n", 32 },
		{ "constant", "addi %0, %1, %3", 0, "\taddi t0, a0, -40\n", 32 },
		{ "modified constant", "addi %0, %1, %c3", 0, "\taddi t0, a0, -40\n", 32 },
		{ "floating", "fmv.d %4, %4", 0, "\tfmv.d fa0, fa0\n", 32 },
		{ "percent", "csrr %0, 100%%", 0, "\tcsrr t0, 100%\n", 32 },
		{ "newline ends", "mv %0, %1\n", 0, "\tmv t0, a0\n", 64 },
		{ "two lines", "mv %0, %1\nmv %1, %0", 0, "\tmv t0, a0\nmv a0, t0\n", 64 },
		{ "semicolon", "mv %0, %1; mv %1, %0", 0, "\tmv t0, a0; mv a0, t0\n", 64 },
		{ "three statements", "nop\nnop\nnop", 0, "\tnop\nnop\nnop\n", 96 },
		{ "basic", "fence.i", 1, "\tfence.i\n", 32 },
		{ "basic percent", "li t0, 100%%", 1, "\tli t0, 100%%\n", 32 },
		{ "empty", "", 0, "", 0 }
	};
	struct cg_asm description;
	struct fixture fx;
	struct cg_inst *inst;
	struct zc_buf expected;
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
		inst = cg_append(fx.block, RV_ASM, 0, NULL);
		inst->inline_asm = &description;
		add_inst(fx.block, RV_RET, 0, cg_opd_none(), cg_opd_none(), cg_opd_none(), cg_opd_none());

		zc_buf_init(&expected);
		zc_buf_puts(&expected, ".L@F.0:\n");
		zc_buf_puts(&expected, cases[number].expected);
		zc_buf_puts(&expected, "\tret\n");
		zc_buf_putc(&expected, 0);
		expect_buffer(cases[number].name, &fx, &expected);
		zc_buf_free(&expected);

		CHECK_U64(rv_inst_length(inst), cases[number].length);
		fixture_close(&fx);
	}

	/* When IR_PASS_COMPRESS is active (and C is allowed), non-empty inline asm is wrapped in .option push/.option norvc/.option pop. */
	memset(&description, 0, sizeof(description));
	description.text = "nop";
	description.is_basic = 1;
	fixture_open(&fx);
	fx.func.passes = IR_PASS_COMPRESS;
	inst = cg_append(fx.block, RV_ASM, 0, NULL);
	inst->inline_asm = &description;
	add_inst(fx.block, RV_RET, 0, cg_opd_none(), cg_opd_none(), cg_opd_none(), cg_opd_none());
	zc_buf_init(&expected);
	zc_buf_puts(&expected, ".L@F.0:\n\t.option\tpush\n\t.option\tnorvc\n\tnop\n\t.option\tpop\n\tret\n");
	zc_buf_putc(&expected, 0);
	expect_buffer("inline asm with compress", &fx, &expected);
	zc_buf_free(&expected);
	fixture_close(&fx);

	/* When ZC_FEAT_RISCV_NO_C is set, inline asm is not wrapped even if IR_PASS_COMPRESS is set. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_COMPRESS;
	fx.module.features = ZC_FEAT_RISCV_NO_C;
	inst = cg_append(fx.block, RV_ASM, 0, NULL);
	inst->inline_asm = &description;
	add_inst(fx.block, RV_RET, 0, cg_opd_none(), cg_opd_none(), cg_opd_none(), cg_opd_none());
	zc_buf_init(&expected);
	zc_buf_puts(&expected, ".L@F.0:\n\tnop\n\tret\n");
	zc_buf_putc(&expected, 0);
	expect_buffer("inline asm with no-c feature", &fx, &expected);
	zc_buf_free(&expected);
	fixture_close(&fx);
}

/* The body of a case that must stop: the name of a register that does not exist. */
static void
stop_register_zero(void)
{
	/* No register is numbered 0. */
	rv_register_name(0, 8);
}

/* The body of a case that must stop: the name of a register past the last. */
static void
stop_register_past(void)
{
	/* The first number after the floating registers. */
	rv_register_name(RV_REG_LIMIT, 8);
}

/* The body of a case that must stop: a virtual register in the text. */
static void
stop_virtual_register(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* A register that allocation has not replaced. */
	fixture_open(&fx);
	add3(fx.block, RV_ADD, reg(CG_VREG_BASE), reg(TX_A1), reg(TX_A2));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a frame address the frame layout has not resolved. */
static void
stop_slot_address(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The frame layout rewrites these before the text is written. */
	fixture_open(&fx);
	add2(fx.block, RV_SLOTADDR, reg(RV_A0), cg_opd_slot(0, 0, 8));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a load from a slot that has no offset yet. */
static void
stop_slot_memory(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* A memory operand on a frame slot. */
	fixture_open(&fx);
	add2(fx.block, RV_LD, reg(RV_A0), cg_opd_slot(0, 0, 8));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a branch condition the hardware has no branch for. */
static void
stop_bad_condition(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* Condition 2 is not one of the six. */
	fixture_open(&fx);
	add4(fx.block, RV_BCC, imm(2), reg(RV_A0), reg(TX_A1), cg_opd_block(0));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a branch to a block that is not there. */
static void
stop_missing_block(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* Only block 0 exists. */
	fixture_open(&fx);
	add1(fx.block, RV_J, cg_opd_block(5));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a sub-word atomic of a word. */
static void
stop_subword_word_size(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The width is a byte or a halfword. */
	fixture_open(&fx);
	add4(fx.block, RV_ATOMIC_SUBWORD, cg_opd_reg(RV_T0, 4), reg(TX_T1), reg(TX_T2), imm(0));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a sub-word atomic of an operation that is a real AMO instruction. */
static void
stop_subword_and(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* And is one AMO on the word, not a loop. */
	fixture_open(&fx);
	add4(fx.block, RV_ATOMIC_SUBWORD, cg_opd_reg(RV_T0, 1), reg(TX_T1), reg(TX_T2), imm(RV_AMO_AND << RV_ATOMIC_FUNCT5_SHIFT));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a sub-word atomic with the doubleword bit. */
static void
stop_subword_wide(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The loop is always on a word. */
	fixture_open(&fx);
	add4(fx.block, RV_ATOMIC_SUBWORD, cg_opd_reg(RV_T0, 1), reg(TX_T1), reg(TX_T2), imm(RV_ATOMIC_WIDE));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a sub-word atomic that names one register twice. */
static void
stop_subword_same_register(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The address is also the old word. */
	fixture_open(&fx);
	add4(fx.block, RV_ATOMIC_SUBWORD, cg_opd_reg(RV_T0, 1), reg(RV_T0), reg(TX_T2), imm(0));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a sub-word atomic that names a register the expansion uses. */
static void
stop_subword_work_register(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* t5 holds the mask. */
	fixture_open(&fx);
	add4(fx.block, RV_ATOMIC_SUBWORD, cg_opd_reg(RV_T0, 1), reg(RV_T5), reg(TX_T2), imm(0));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a sub-word atomic whose value is in a register other than t2. */
static void
stop_subword_value_register(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The form fixes the value to t2, so a0 is refused even though the expansion does not use it. */
	fixture_open(&fx);
	add4(fx.block, RV_ATOMIC_SUBWORD, cg_opd_reg(RV_T0, 1), reg(TX_T1), reg(RV_A0), imm(0));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a sub-word atomic whose old word is in a register other than t0. */
static void
stop_subword_old_register(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* A compare and exchange with the expected value in t3. */
	fixture_open(&fx);
	add3(fx.block, RV_ATOMIC_SUBWORD, cg_opd_reg(TX_T3, 2), reg(TX_T1), reg(TX_T2));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a sub-word atomic with two operands. */
static void
stop_subword_two_operands(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* Three or four operands are the forms. */
	fixture_open(&fx);
	add2(fx.block, RV_ATOMIC_SUBWORD, cg_opd_reg(RV_T0, 1), reg(TX_T1));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a sub-word atomic whose fourth operand is a register. */
static void
stop_subword_register_immediate(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The ordering and the operation are an immediate. */
	fixture_open(&fx);
	add4(fx.block, RV_ATOMIC_SUBWORD, cg_opd_reg(RV_T0, 1), reg(TX_T1), reg(TX_T2), reg(TX_T3));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: an atomic operation the instruction set has no instruction for. */
static void
stop_bad_amo(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* funct5 2 is lr, not a memory operation. */
	fixture_open(&fx);
	add4(fx.block, RV_AMO, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(2 << RV_ATOMIC_FUNCT5_SHIFT));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a compare-and-swap of a size that is not a word or a doubleword. */
static void
stop_bad_swap_size(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* A halfword. */
	fixture_open(&fx);
	add4(fx.block, RV_CAS, cg_opd_reg(RV_A0, 2), reg(TX_A1), reg(TX_A2), reg(TX_A3));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a fence of an empty set. */
static void
stop_empty_fence(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* No predecessor. */
	fixture_open(&fx);
	add1(fx.block, RV_FENCE, imm(3));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: the address of a symbol reached as a call. */
static void
stop_address_by_call(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* An address has a pair only for a direct or a GOT reference. */
	fixture_open(&fx);
	add2(fx.block, RV_LA, reg(RV_A0), cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_CALL));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: the slot of the GOT of a symbol with an offset. */
static void
stop_got_with_offset(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The slot holds the symbol's own address. */
	fixture_open(&fx);
	add2(fx.block, RV_LA, reg(RV_A0), cg_opd_sym(fx.data_symbol + 1, 8, CG_REF_GOT));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a call of a symbol with an offset. */
static void
stop_call_with_offset(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* A call goes to a function, not to a place inside it. */
	fixture_open(&fx);
	add2(fx.block, RV_CALL, cg_opd_sym(fx.data_symbol + 1, 4, CG_REF_CALL), imm(0));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: the length of the opcode 0. */
static void
stop_length_of_zero(void)
{
	struct cg_inst inst;

	/* No opcode is numbered 0. */
	memset(&inst, 0, sizeof(inst));
	rv_inst_length(&inst);
}

/* The body of a case that must stop: the length of the first number past the opcodes. */
static void
stop_length_past_last(void)
{
	struct cg_inst inst;

	/* The limit is not an opcode. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = RV_OP_LIMIT;
	rv_inst_length(&inst);
}

/* The body of a case that must stop: a load-reserved whose first operand is not a register. */
static void
stop_atomic_result_immediate(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The result register is missing. */
	fixture_open(&fx);
	add3(fx.block, RV_LR, imm(1), reg(TX_A1), imm(0));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a load-reserved whose address is not a register. */
static void
stop_atomic_address_immediate(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The address register is missing. */
	fixture_open(&fx);
	add3(fx.block, RV_LR, reg(RV_A0), imm(1), imm(0));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a store-conditional whose value is not a register. */
static void
stop_atomic_value_immediate(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The value register is missing. */
	fixture_open(&fx);
	add4(fx.block, RV_SC, reg(RV_A0), reg(TX_A1), imm(1), imm(0));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a store-conditional whose ordering is a register. */
static void
stop_atomic_ordering_register(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The ordering is an immediate. */
	fixture_open(&fx);
	add4(fx.block, RV_SC, reg(RV_A0), reg(TX_A1), reg(TX_A2), reg(TX_A3));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a compare-and-swap whose address is not a register. */
static void
stop_swap_address_immediate(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The address register is missing. */
	fixture_open(&fx);
	add4(fx.block, RV_CAS, reg(RV_A0), imm(1), reg(TX_A2), reg(TX_A3));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a compare-and-swap whose old value is not a register. */
static void
stop_swap_result_immediate(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The old value's register is missing. */
	fixture_open(&fx);
	add4(fx.block, RV_CAS, imm(1), reg(TX_A1), reg(TX_A2), reg(TX_A3));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a compare-and-swap whose expected value is not a register. */
static void
stop_swap_expected_immediate(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The expected value's register is missing. */
	fixture_open(&fx);
	add4(fx.block, RV_CAS, reg(RV_A0), reg(TX_A1), imm(2), reg(TX_A3));
	write_body(&fx, &actual);
}

/* The body of a case that must stop: a compare-and-swap whose new value is not a register. */
static void
stop_swap_new_immediate(void)
{
	struct fixture fx;
	struct zc_buf actual;

	/* The new value's register is missing. */
	fixture_open(&fx);
	add4(fx.block, RV_CAS, reg(RV_A0), reg(TX_A1), reg(TX_A2), imm(3));
	write_body(&fx, &actual);
}

/* Checks the instructions the text does not write: they stop the program, so that no wrong text is produced. */
static void
test_rv_emit_refusals(void)
{
	/* A register that does not exist has no name. */
	expect_stop("register 0", stop_register_zero);
	expect_stop("register past the last", stop_register_past);

	/* The text is written for allocated code only. */
	expect_stop("virtual register", stop_virtual_register);
	expect_stop("slot address", stop_slot_address);
	expect_stop("slot memory", stop_slot_memory);

	/* A form the instruction set has no instruction for. */
	expect_stop("branch condition 2", stop_bad_condition);
	expect_stop("branch to a missing block", stop_missing_block);
	expect_stop("sub-word atomic of a word", stop_subword_word_size);
	expect_stop("sub-word atomic of and", stop_subword_and);
	expect_stop("sub-word atomic with the doubleword bit", stop_subword_wide);
	expect_stop("sub-word atomic with one register twice", stop_subword_same_register);
	expect_stop("sub-word atomic with a work register", stop_subword_work_register);
	expect_stop("sub-word atomic with a value register other than t2", stop_subword_value_register);
	expect_stop("sub-word atomic with an old register other than t0", stop_subword_old_register);
	expect_stop("sub-word atomic with two operands", stop_subword_two_operands);
	expect_stop("sub-word atomic with a register immediate", stop_subword_register_immediate);
	expect_stop("atomic operation that is lr", stop_bad_amo);
	expect_stop("swap of a halfword", stop_bad_swap_size);
	expect_stop("fence with an empty set", stop_empty_fence);
	expect_stop("address through a call reference", stop_address_by_call);
	expect_stop("GOT slot with an offset", stop_got_with_offset);
	expect_stop("call with an offset", stop_call_with_offset);
	expect_stop("length of opcode 0", stop_length_of_zero);
	expect_stop("length of the limit", stop_length_past_last);
	expect_stop("atomic with an immediate result", stop_atomic_result_immediate);
	expect_stop("atomic with an immediate address", stop_atomic_address_immediate);
	expect_stop("atomic with an immediate value", stop_atomic_value_immediate);
	expect_stop("atomic with a register ordering", stop_atomic_ordering_register);
	expect_stop("swap with an immediate old value", stop_swap_result_immediate);
	expect_stop("swap with an immediate address", stop_swap_address_immediate);
	expect_stop("swap with an immediate expected value", stop_swap_expected_immediate);
	expect_stop("swap with an immediate new value", stop_swap_new_immediate);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_rv_emit_registers();
	test_rv_emit_memory_forms();
	test_rv_emit_pcrel_pair();
	test_rv_emit_got_pair();
	test_rv_emit_call_forms();
	test_rv_emit_li_sequences();
	test_rv_emit_jump_table();
	test_rv_emit_block_labels();
	test_rv_emit_jump_before_instruction();
	test_rv_emit_fp_rounding();
	test_rv_emit_long_branch();
	test_rv_emit_placed_branch();
	test_rv_emit_c17_forms();
	test_rv_emit_atomic_subword();
	test_rv_emit_lengths();
	test_rv_emit_asm();
	test_rv_emit_refusals();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_emit");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
