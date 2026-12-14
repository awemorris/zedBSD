/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the m68k assembly text.
 *
 * Each test builds a machine function by hand, writes it with
 * m68k_emit_body and compares the text with lines written by hand from the
 * Motorola syntax: the source first, the destination last, a size suffix on
 * the mnemonic, a tab between the mnemonic and its operands, registers with a
 * percent sign (a7 is %sp).  The function under test is the third symbol of
 * its module (the two runtime functions come first), so its labels are
 * ".L@.<block>".  The condition names are those of the manual's table of
 * conditions and the floating point predicates those of its table of
 * predicates.
 *
 * The text is also run through the assembler and the independent decoder: a
 * line with no symbol and no branch must decode to exactly the text written,
 * and the others to the same mnemonic, so a line that is spelled in a way the
 * assembler does not accept, or whose operands are in the wrong order, is
 * found without comparing bytes.  Whole functions are compiled from IR text
 * through lowering, allocation, frame layout and emission, and the text they
 * make is checked the same way, with the frame size read from the text.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"
#include "tests/m68kdec.h"

/* The longest text of one line the tests keep. */
#define LINE_MAX_TEXT		256

/* The module, the symbols and the machine function one test writes. */
struct emit_fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	uint32_t function_symbol;	/* the function itself, which numbers the labels */
	uint32_t call_symbol;		/* an undefined function to call */
	uint32_t data_symbol;		/* a data object to address */
};

/*
 * The condition names by the 4-bit condition field of Bcc and Scc, from the manual's table of conditions
 * (true, false, high, low or same, carry clear, carry set, not equal, equal, overflow clear, overflow set,
 * plus, minus, greater or equal, less than, greater than, less or equal).
 */
static const char *const manual_conditions[16] = {
	"t", "f", "hi", "ls", "cc", "cs", "ne", "eq", "vc", "vs", "pl", "mi", "ge", "lt", "gt", "le"
};

/* Compares two texts line by line and reports the first line that differs, naming the case. */
static void
compare_text(
	const char *name,
	const char *actual,
	const char *expected)
{
	char actual_line[LINE_MAX_TEXT];
	char expected_line[LINE_MAX_TEXT];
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

/* Starts a module with the symbols the tests use and an empty machine function named "f". */
static void
fixture_open(
	struct emit_fixture *fx)
{
	/* The module of the m68k target and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_m68k_emit", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_m68k, &fx->diag);

	/* The symbols, numbered in the order they are made: the runtime functions memcpy and memset come first. */
	fx->function_symbol = ir_symbol_get(&fx->module, "f", IR_SYM_FUNCTION);
	fx->call_symbol = ir_symbol_get(&fx->module, "sym_g", IR_SYM_FUNCTION);
	fx->data_symbol = ir_symbol_get(&fx->module, "sym_d", IR_SYM_OBJECT);
	CHECK(fx->function_symbol >= 2);

	/* The machine function has the name of the symbol, which is how the emitter finds its number. */
	cg_func_init(&fx->func, &fx->arena, "f");
}

/* Frees what a fixture holds. */
static void
fixture_close(
	struct emit_fixture *fx)
{
	/* The machine function first, since its arena holds the tables. */
	cg_func_free(&fx->func);
	zc_arena_free(&fx->arena);
	ir_module_free(&fx->module);
}

/* Appends an instruction of no operand to a block. */
static void
add0(
	struct cg_block *block,
	uint32_t opcode)
{
	cg_append(block, opcode, 0, NULL);
}

/* Appends an instruction of one operand to a block. */
static void
add1(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	inst = cg_append(block, opcode, 1, NULL);
	inst->op[0] = first;
}

/* Appends an instruction of two operands (source first) to a block. */
static void
add2(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	inst = cg_append(block, opcode, 2, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands to a block. */
static void
add3(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	inst = cg_append(block, opcode, 3, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Returns a register operand accessed with size bytes. */
static struct cg_operand
reg(
	cg_reg number,
	unsigned size)
{
	return cg_opd_reg(number, size);
}

/* Returns a register operand of 4 bytes. */
static struct cg_operand
reg4(
	cg_reg number)
{
	return cg_opd_reg(number, 4);
}

/* Returns an immediate operand. */
static struct cg_operand
imm(
	int64_t value)
{
	return cg_opd_imm(value, 4);
}

/* Returns a memory operand of size bytes at base plus displacement. */
static struct cg_operand
mem(
	cg_reg base,
	int64_t disp,
	unsigned size)
{
	return cg_opd_mem(base, CG_REG_NONE, 1, disp, size);
}

/* Returns a memory operand of 4 bytes at base plus index times scale plus displacement. */
static struct cg_operand
mem_indexed(
	cg_reg base,
	cg_reg index,
	unsigned scale,
	int64_t disp)
{
	return cg_opd_mem(base, index, scale, disp, 4);
}

/* Returns a memory operand with a base register, and an index register of scale 4 when there is one, added to what it names. */
static struct cg_operand
with_base(
	struct cg_operand operand,
	cg_reg base,
	cg_reg index)
{
	/* The registers are added to the symbol the operand names. */
	operand.u.mem.base = base;
	operand.u.mem.index = index;
	operand.u.mem.scale = 4;

	/* Succeeded: the operand. */
	return operand;
}

/*
 * Assembles text for m68k and decodes the code section it makes, instruction by instruction, with the
 * decoder written from the programmer's reference manual.
 *
 * Every instruction line of the text (a tab, then a name that does not start with a dot) must decode to
 * an instruction.  A line that names no symbol and no label must decode to the same text, apart from
 * the tab; the others to the same mnemonic.  When data follows an instruction (a jump table), only the
 * assembly itself is checked.
 */
static void
check_assembles(
	const char *name,
	const char *text,
	int decode)
{
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_buf source;
	const struct zc_obj_section *section;
	const unsigned char *bytes;
	char decoded[LINE_MAX_TEXT];
	char line[LINE_MAX_TEXT];
	const char *cursor;
	size_t length;
	size_t position;
	size_t size;
	unsigned inst_length;
	unsigned line_count;
	unsigned decoded_count;
	uint32_t section_index;
	int status;
	int exact;

	/* Puts the text in a code section. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "\t.text\n");
	zc_buf_puts(&source, text);

	/* Assembles it; the assembler must have said nothing. */
	zc_diag_init(&diag, "test_m68k_emit", stderr);
	zc_obj_init(&obj, &zc_target_m68k);
	status = as_assemble("emit.s", (const char *)source.data, source.length, &zc_target_m68k, &obj, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);
	if (status != 0) {
		printf("  in case %s: the text does not assemble\n", name);
		zc_obj_free(&obj);
		zc_buf_free(&source);
		return;
	}

	/* Finds the code. */
	section_index = zc_obj_find_section(&obj, ".text");
	CHECK(section_index != ZC_OBJ_NONE);
	if (section_index == ZC_OBJ_NONE || !decode) {
		zc_obj_free(&obj);
		zc_buf_free(&source);
		return;
	}

	section = zc_obj_section_at(&obj, section_index);
	bytes = (const unsigned char *)section->data.data;
	size = section->data.length;

	/* Walks the lines of the text in step with the instructions the decoder finds. */
	position = 0;
	line_count = 0;
	decoded_count = 0;
	cursor = text;
	while (*cursor != '\0') {
		length = strcspn(cursor, "\n");
		if (length > sizeof(line) - 1)
			length = sizeof(line) - 1;

		memcpy(line, cursor, length);
		line[length] = '\0';
		cursor += strcspn(cursor, "\n");
		if (*cursor == '\n')
			cursor++;

		/* A label or a directive is no instruction. */
		if (line[0] != '\t' || line[1] == '.')
			continue;

		line_count++;
		status = -1;
		inst_length = 0;
		if (position < size)
			status = m68kdec_decode(bytes + position, size - position, decoded, sizeof(decoded), &inst_length);

		CHECK_I64(status, 0);
		if (status != 0) {
			printf("  in case %s, line %u (%s): not decoded\n", name, line_count, line + 1);
			break;
		}

		position += inst_length;
		decoded_count++;

		/* A line that names a symbol or a label has a field the assembler leaves to the linker, so only its mnemonic is compared. */
		exact = 1;
		if (strstr(line, "sym_") != NULL || strstr(line, ".L") != NULL || strstr(line, "__m68k_read_tp") != NULL)
			exact = 0;

		/* A branch has the distance to its target as its operand in the decoder's text. */
		if (line[1] == 'b' || strncmp(line + 1, "fb", 2) == 0)
			exact = 0;

		if (exact) {
			CHECK_STR(decoded, line + 1);
		} else {
			CHECK(strncmp(decoded, line + 1, strcspn(line + 1, "\t")) == 0);
		}

		if (strncmp(decoded, line + 1, strcspn(line + 1, "\t")) != 0)
			printf("  in case %s, line %u: %s\n", name, line_count, line + 1);
	}

	/* Every byte of the code belongs to one of the lines. */
	CHECK_U64(position, size);
	CHECK_U64(decoded_count, line_count);
	zc_obj_free(&obj);
	zc_buf_free(&source);
}

/*
 * Appends one line of expected text and a newline.
 *
 * The labels of the function are numbered by the symbol of the function, which depends on how many runtime
 * functions the module starts with, so the lines write the number as an at sign (".L@.1") and this puts the
 * number in its place.
 */
static void
put_expected_line(
	struct zc_buf *out,
	const char *line,
	uint32_t function_symbol)
{
	const char *found;

	/* Copies the line, replacing each ".L@." by the label prefix of the function. */
	found = strstr(line, ".L@.");
	while (found != NULL) {
		zc_buf_append(out, line, (size_t)(found - line));
		zc_buf_printf(out, ".L%u.", (unsigned)function_symbol);
		line = found + 4;
		found = strstr(line, ".L@.");
	}

	zc_buf_puts(out, line);
	zc_buf_putc(out, '\n');
}

/* Copies a text of several lines into out, filling in the function's label prefix of each ".L@." in it. */
static void
expand_labels(
	struct zc_buf *out,
	const char *text,
	uint32_t function_symbol)
{
	char line[LINE_MAX_TEXT];
	size_t length;

	/* Takes the lines one at a time; put_expected_line ends each with a newline. */
	while (*text != '\0') {
		length = strcspn(text, "\n");
		if (length > sizeof(line) - 1)
			length = sizeof(line) - 1;

		memcpy(line, text, length);
		line[length] = '\0';
		put_expected_line(out, line, function_symbol);
		text += strcspn(text, "\n");
		if (*text == '\n')
			text++;
	}
}

/* Writes the function of a fixture and compares the text with the lines (ended by NULL), each ended by a newline; with decode the text is also assembled and decoded. */
static void
expect_text_with(
	const char *name,
	struct emit_fixture *fx,
	const char *const *lines,
	int decode)
{
	struct zc_buf actual;
	struct zc_buf expected;
	size_t number;

	/* The text of the emitter, ended with a NUL so that it compares as a string. */
	zc_buf_init(&actual);
	m68k_emit_body(&fx->func, &fx->module, &actual);
	zc_buf_putc(&actual, 0);

	/* The text written by hand. */
	zc_buf_init(&expected);
	for (number = 0;
	     lines[number] != NULL;
	     number++)
		put_expected_line(&expected, lines[number], fx->function_symbol);

	zc_buf_putc(&expected, 0);
	compare_text(name, (const char *)actual.data, (const char *)expected.data);

	/* The assembler and the decoder read the text the emitter wrote. */
	check_assembles(name, (const char *)actual.data, decode);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
}

/* Writes the function of a fixture, compares it, and runs the text through the assembler and the decoder. */
static void
expect_text(
	const char *name,
	struct emit_fixture *fx,
	const char *const *lines)
{
	expect_text_with(name, fx, lines, 1);
}

/* Checks the names of every register at every size the target gives it. */
static void
check_register_names(void)
{
	static const unsigned data_sizes[3] = { 1, 2, 4 };
	static const char *const data_names[8] = { "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7" };
	static const char *const address_names[8] = { "a0", "a1", "a2", "a3", "a4", "a5", "a6", "sp" };
	static const char *const float_names[8] = { "fp0", "fp1", "fp2", "fp3", "fp4", "fp5", "fp6", "fp7" };
	unsigned number;
	unsigned size_index;

	/* The eight data registers at a byte, a word and a long. */
	for (number = 0;
	     number < 8;
	     number++) {
		for (size_index = 0;
		     size_index < 3;
		     size_index++)
			CHECK_STR(m68k_register_name(M68K_D0 + number, data_sizes[size_index]), data_names[number]);
	}

	/* The address registers at a word and a long; a7 is the stack pointer. */
	for (number = 0;
	     number < 8;
	     number++) {
		CHECK_STR(m68k_register_name(M68K_A0 + number, 2), address_names[number]);
		CHECK_STR(m68k_register_name(M68K_A0 + number, 4), address_names[number]);
	}

	/* The floating point registers have one name whatever the size of the access. */
	for (number = 0;
	     number < 8;
	     number++) {
		CHECK_STR(m68k_register_name(M68K_FP0 + number, 4), float_names[number]);
		CHECK_STR(m68k_register_name(M68K_FP0 + number, 8), float_names[number]);
		CHECK_STR(m68k_register_name(M68K_FP0 + number, 12), float_names[number]);
	}

	/* The two registers of parsed assembly. */
	CHECK_STR(m68k_register_name(M68K_FPCR, 4), "fpcr");
	CHECK_STR(m68k_register_name(M68K_PC, 4), "pc");
}

/* Checks the moves, the quick forms, lea and pea over registers, immediates and memory. */
static void
test_emit_moves(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tmove.l\t%d0, %d1",
		"\tmove.b\t%d2, %d3",
		"\tmove.w\t%d4, %d5",
		"\tmove.l\t#100000, %d0",
		"\tmove.l\t#-5, %d1",
		"\tmove.l\t8(%a6), %d0",
		"\tmove.l\t-4(%a6), %d1",
		"\tmove.l\t(%a0), %d2",
		"\tmove.w\t%d1, 6(%a0)",
		"\tmove.l\t4(%a0), -8(%a6)",
		"\tmove.l\t%a0, %d0",
		"\tmove.l\t%sp, %d0",
		"\tmove.b\t#5, (%a0)",
		"\tmove.l\t(4,%a0,%d1.l*4), %d0",
		"\tmove.l\t(-8,%a1,%a2.l*1), %d0",
		"\tmove.l\t4096, %d0",
		"\tmove.l\t%d0, 65536",
		"\tmove.l\t0, %d0",
		"\tmovea.l\t%d0, %a0",
		"\tmovea.l\t#5, %a1",
		"\tmovea.l\t%d0, %sp",
		"\tmovea.w\t4(%a6), %a1",
		"\tmovea.l\t4(%a6), %a2",
		"\tmovea.w\t%d1, %a0",
		"\tmovea.l\t#5, %a0",
		"\tmoveq\t#5, %d0",
		"\tmoveq\t#-128, %d1",
		"\tlea\t-8(%a6), %a0",
		"\tlea\t(%a0), %a1",
		"\tlea\t(4,%a0,%d1.l*4), %a1",
		"\tpea\t8(%a6)",
		"\tpea\t(%a0)",
		"\tclr.l\t%d0",
		"\tclr.w\t4(%a6)",
		"\tclr.b\t(%a0)",
		"\tswap\t%d0",
		"\trts",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* Register to register at each size, the constant forms and memory on either side. */
	add2(block, M68K_MOVE, reg(M68K_D0, 4), reg(M68K_D1, 4));
	add2(block, M68K_MOVE, reg(M68K_D2, 1), reg(M68K_D3, 1));
	add2(block, M68K_MOVE, reg(M68K_D4, 2), reg(M68K_D5, 2));
	add2(block, M68K_MOVE, imm(100000), reg4(M68K_D0));
	add2(block, M68K_MOVE, imm(-5), reg4(M68K_D1));
	add2(block, M68K_MOVE, mem(M68K_A6, 8, 4), reg4(M68K_D0));
	add2(block, M68K_MOVE, mem(M68K_A6, -4, 4), reg4(M68K_D1));
	add2(block, M68K_MOVE, mem(M68K_A0, 0, 4), reg4(M68K_D2));
	add2(block, M68K_MOVE, reg(M68K_D1, 2), mem(M68K_A0, 6, 2));
	add2(block, M68K_MOVE, mem(M68K_A0, 4, 4), mem(M68K_A6, -8, 4));

	/* An address register as the source, the stack pointer under its name, an immediate to memory and the indexed forms. */
	add2(block, M68K_MOVE, reg4(M68K_A0), reg4(M68K_D0));
	add2(block, M68K_MOVE, reg4(M68K_A7), reg4(M68K_D0));
	add2(block, M68K_MOVE, imm(5), mem(M68K_A0, 0, 1));
	add2(block, M68K_MOVE, mem_indexed(M68K_A0, M68K_D1, 4, 4), reg4(M68K_D0));
	add2(block, M68K_MOVE, mem_indexed(M68K_A1, M68K_A2, 1, -8), reg4(M68K_D0));
	add2(block, M68K_MOVE, cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 4096, 4), reg4(M68K_D0));
	add2(block, M68K_MOVE, reg4(M68K_D0), cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 65536, 4));
	add2(block, M68K_MOVE, cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 0, 4), reg4(M68K_D0));

	/* A move into an address register is movea whichever opcode the lowering used; the word source is sign extended. */
	add2(block, M68K_MOVE, reg4(M68K_D0), reg4(M68K_A0));
	add2(block, M68K_MOVEA, imm(5), reg4(M68K_A1));
	add2(block, M68K_MOVEA, reg4(M68K_D0), reg4(M68K_A7));
	add2(block, M68K_MOVEA, mem(M68K_A6, 4, 2), reg4(M68K_A1));
	add2(block, M68K_MOVEA, mem(M68K_A6, 4, 4), reg4(M68K_A2));
	add2(block, M68K_MOVEA, reg(M68K_D1, 2), reg4(M68K_A0));
	add2(block, M68K_MOVEA, cg_opd_imm(5, 2), reg4(M68K_A0));
	add2(block, M68K_MOVEQ, imm(5), reg4(M68K_D0));
	add2(block, M68K_MOVEQ, imm(-128), reg4(M68K_D1));

	/* The address of memory, and the one-operand forms. */
	add2(block, M68K_LEA, mem(M68K_A6, -8, 4), reg4(M68K_A0));
	add2(block, M68K_LEA, mem(M68K_A0, 0, 4), reg4(M68K_A1));
	add2(block, M68K_LEA, mem_indexed(M68K_A0, M68K_D1, 4, 4), reg4(M68K_A1));
	add1(block, M68K_PEA, mem(M68K_A6, 8, 4));
	add1(block, M68K_PEA, mem(M68K_A0, 0, 4));
	add1(block, M68K_CLR, reg4(M68K_D0));
	add1(block, M68K_CLR, mem(M68K_A6, 4, 2));
	add1(block, M68K_CLR, mem(M68K_A0, 0, 1));
	add1(block, M68K_SWAP, reg4(M68K_D0));
	add1(block, M68K_RTS, imm(0));
	expect_text("moves", &fx, expected);
	fixture_close(&fx);
}

/* Checks the arithmetic, the logic and the shifts, including the address and immediate forms. */
static void
test_emit_arithmetic(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tadd.l\t%d1, %d0",
		"\tadd.l\t#5, %d0",
		"\tadd.l\t4(%a6), %d0",
		"\tadd.w\t%d1, 4(%a6)",
		"\taddi.l\t#5, 4(%a6)",
		"\tadd.b\t#1, %d0",
		"\tadda.l\t%d0, %a0",
		"\tadda.l\t#4, %sp",
		"\tadda.l\t#-4, %a0",
		"\tsub.l\t%d1, %d0",
		"\tsub.l\t#5, %d0",
		"\tsubi.l\t#5, 4(%a6)",
		"\tsuba.l\t%d0, %a1",
		"\tsuba.l\t#8, %sp",
		"\tand.l\t%d1, %d0",
		"\tand.l\t#255, %d0",
		"\tandi.b\t#1, 4(%a6)",
		"\tor.l\t%d1, %d0",
		"\tor.l\t#16, %d0",
		"\tori.w\t#3, 4(%a6)",
		"\teor.l\t%d1, %d0",
		"\teori.l\t#1, %d0",
		"\teori.b\t#5, 4(%a6)",
		"\teor.w\t%d1, 4(%a6)",
		"\taddx.l\t%d1, %d0",
		"\tsubx.l\t%d1, %d0",
		"\tnot.l\t%d0",
		"\tnot.b\t%d0",
		"\tneg.l\t%d0",
		"\tneg.w\t4(%a6)",
		"\tnegx.l\t%d0",
		"\text.l\t%d0",
		"\text.w\t%d0",
		"\textb.l\t%d0",
		"\tmuls.l\t%d1, %d0",
		"\tmuls.l\t#16843009, %d0",
		"\tmulu.l\t4(%a6), %d0",
		"\tdivs.l\t%d1, %d0",
		"\tdivu.l\t%d1, %d0",
		"\tdivsl.l\t%d2, %d1:%d0",
		"\tdivul.l\t%d3, %d1:%d2",
		"\tlsl.l\t#3, %d0",
		"\tlsl.l\t%d1, %d0",
		"\tlsr.l\t#8, %d0",
		"\tlsr.l\t%d1, %d0",
		"\tasr.l\t#1, %d0",
		"\tasr.l\t%d2, %d3",
		"\tlsl.w\t#2, %d0",
		"\trts",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* Add: a register, a constant and memory as the source; an address register, and memory with a constant, as the destination. */
	add2(block, M68K_ADD, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_ADD, imm(5), reg4(M68K_D0));
	add2(block, M68K_ADD, mem(M68K_A6, 4, 4), reg4(M68K_D0));
	add2(block, M68K_ADD, reg(M68K_D1, 2), mem(M68K_A6, 4, 2));
	add2(block, M68K_ADD, imm(5), mem(M68K_A6, 4, 4));
	add2(block, M68K_ADD, imm(1), reg(M68K_D0, 1));
	add2(block, M68K_ADD, reg4(M68K_D0), reg4(M68K_A0));
	add2(block, M68K_ADD, imm(4), reg4(M68K_A7));
	add2(block, M68K_ADD, imm(-4), reg4(M68K_A0));

	/* Subtract the same way. */
	add2(block, M68K_SUB, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_SUB, imm(5), reg4(M68K_D0));
	add2(block, M68K_SUB, imm(5), mem(M68K_A6, 4, 4));
	add2(block, M68K_SUB, reg4(M68K_D0), reg4(M68K_A1));
	add2(block, M68K_SUB, imm(8), reg4(M68K_A7));

	/* The logical instructions have no address form; eor takes a register source, or an immediate through eori. */
	add2(block, M68K_AND, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_AND, imm(255), reg4(M68K_D0));
	add2(block, M68K_AND, imm(1), mem(M68K_A6, 4, 1));
	add2(block, M68K_OR, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_OR, imm(16), reg4(M68K_D0));
	add2(block, M68K_OR, imm(3), mem(M68K_A6, 4, 2));
	add2(block, M68K_EOR, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_EOR, imm(1), reg4(M68K_D0));
	add2(block, M68K_EOR, imm(5), mem(M68K_A6, 4, 1));
	add2(block, M68K_EOR, reg(M68K_D1, 2), mem(M68K_A6, 4, 2));

	/* The extended forms, the one-operand forms and the extensions. */
	add2(block, M68K_ADDX, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_SUBX, reg4(M68K_D1), reg4(M68K_D0));
	add1(block, M68K_NOT, reg4(M68K_D0));
	add1(block, M68K_NOT, reg(M68K_D0, 1));
	add1(block, M68K_NEG, reg4(M68K_D0));
	add1(block, M68K_NEG, mem(M68K_A6, 4, 2));
	add1(block, M68K_NEGX, reg4(M68K_D0));
	add1(block, M68K_EXT, reg4(M68K_D0));
	add1(block, M68K_EXT, reg(M68K_D0, 2));
	add1(block, M68K_EXTB, reg4(M68K_D0));

	/* Multiplication and division, 32 bits by 32 bits, and the pair that leaves the remainder in the first register of the pair. */
	add2(block, M68K_MULS, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_MULS, imm(16843009), reg4(M68K_D0));
	add2(block, M68K_MULU, mem(M68K_A6, 4, 4), reg4(M68K_D0));
	add2(block, M68K_DIVS, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_DIVU, reg4(M68K_D1), reg4(M68K_D0));
	add3(block, M68K_DIVSL, reg4(M68K_D2), reg4(M68K_D1), reg4(M68K_D0));
	add3(block, M68K_DIVUL, reg4(M68K_D3), reg4(M68K_D1), reg4(M68K_D2));

	/* The shifts by a constant and by a register. */
	add2(block, M68K_LSL, imm(3), reg4(M68K_D0));
	add2(block, M68K_LSL, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_LSR, imm(8), reg4(M68K_D0));
	add2(block, M68K_LSR, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_ASR, imm(1), reg4(M68K_D0));
	add2(block, M68K_ASR, reg4(M68K_D2), reg4(M68K_D3));
	add2(block, M68K_LSL, imm(2), reg(M68K_D0, 2));
	add1(block, M68K_RTS, imm(0));
	expect_text("arithmetic", &fx, expected);
	fixture_close(&fx);
}

/* Checks the compare and swap: the width is the one of its register operands and the registers come before the memory. */
static void
test_emit_compare_and_swap(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tcas.b\t%d0, %d1, (%a0)",
		"\tcas.w\t%d2, %d3, 8(%a1)",
		"\tcas.l\t%d4, %d5, (%a2)",
		"\trts",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add3(block, M68K_CAS, reg(M68K_D0, 1), reg(M68K_D1, 1), mem(M68K_A0, 0, 1));
	add3(block, M68K_CAS, reg(M68K_D2, 2), reg(M68K_D3, 2), mem(M68K_A1, 8, 2));
	add3(block, M68K_CAS, reg4(M68K_D4), reg4(M68K_D5), mem(M68K_A2, 0, 4));
	add1(block, M68K_RTS, imm(0));
	expect_text("compare and swap", &fx, expected);
	fixture_close(&fx);
}

/* Checks the compares, the tests, and the set and branch on every integer condition. */
static void
test_emit_conditions(void)
{
	static const char *const expected_compares[] = {
		".L@.0:",
		"\tcmp.l\t%d1, %d0",
		"\tcmp.l\t#5, %d0",
		"\tcmp.b\t#5, %d0",
		"\tcmp.w\t4(%a6), %d1",
		"\tcmpa.l\t%d0, %a0",
		"\tcmpa.l\t#4, %a1",
		"\tcmpi.l\t#5, 4(%a6)",
		"\tcmpa.l\t%d1, %a2",
		"\tcmpa.w\t%d1, %a2",
		"\ttst.l\t%d0",
		"\ttst.b\t%d0",
		"\ttst.w\t4(%a6)",
		"\trts",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf expected;
	struct zc_buf actual;
	struct zc_buf wanted;
	char line[64];
	unsigned condition;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add2(block, M68K_CMP, reg4(M68K_D1), reg4(M68K_D0));
	add2(block, M68K_CMP, imm(5), reg4(M68K_D0));
	add2(block, M68K_CMP, imm(5), reg(M68K_D0, 1));
	add2(block, M68K_CMP, mem(M68K_A6, 4, 2), reg(M68K_D1, 2));
	add2(block, M68K_CMP, reg4(M68K_D0), reg4(M68K_A0));
	add2(block, M68K_CMP, imm(4), reg4(M68K_A1));
	add2(block, M68K_CMP, imm(5), mem(M68K_A6, 4, 4));
	add2(block, M68K_CMPA, reg4(M68K_D1), reg4(M68K_A2));
	add2(block, M68K_CMPA, reg(M68K_D1, 2), reg(M68K_A2, 2));
	add1(block, M68K_TST, reg4(M68K_D0));
	add1(block, M68K_TST, reg(M68K_D0, 1));
	add1(block, M68K_TST, mem(M68K_A6, 4, 2));
	add1(block, M68K_RTS, imm(0));
	expect_text("compares", &fx, expected_compares);
	fixture_close(&fx);

	/* A set on each of the 16 conditions, and a branch on each but true and false, which no branch instruction has. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	zc_buf_init(&expected);
	zc_buf_puts(&expected, ".L@.0:\n");
	for (condition = 0;
	     condition < 16;
	     condition++) {
		add2(block, M68K_SCC, imm((int64_t)condition), reg(M68K_D0, 1));
		sprintf(line, "\ts%s\t%%d0\n", manual_conditions[condition]);
		zc_buf_puts(&expected, line);
	}

	for (condition = 2;
	     condition < 16;
	     condition++) {
		add2(block, M68K_BCC, imm((int64_t)condition), cg_opd_block(1));
		sprintf(line, "\tb%s.l\t.L@.1\n", manual_conditions[condition]);
		zc_buf_puts(&expected, line);
	}

	add1(block, M68K_BRA, cg_opd_block(1));
	zc_buf_puts(&expected, "\tbra.l\t.L@.1\n.L@.1:\n\trts\n");
	block = cg_block_new(&fx.func);
	add1(block, M68K_RTS, imm(0));
	zc_buf_putc(&expected, 0);

	/* The text compared line by line with the one made from the manual's names, then assembled and decoded. */
	zc_buf_init(&actual);
	m68k_emit_body(&fx.func, &fx.module, &actual);
	zc_buf_putc(&actual, 0);
	zc_buf_init(&wanted);
	expand_labels(&wanted, (const char *)expected.data, fx.function_symbol);
	zc_buf_putc(&wanted, 0);
	compare_text("conditions", (const char *)actual.data, (const char *)wanted.data);
	zc_buf_free(&wanted);

	check_assembles("conditions", (const char *)actual.data, 1);
	CHECK(strstr((const char *)actual.data, "\tseq\t%d0\n") != NULL);
	CHECK(strstr((const char *)actual.data, "\tscc\t%d0\n") != NULL);
	CHECK(strstr((const char *)actual.data, "\tsle\t%d0\n") != NULL);
	CHECK(strstr((const char *)actual.data, "\tbhi.l\t.L") != NULL);
	CHECK(strstr((const char *)actual.data, "\tble.l\t.L") != NULL);
	CHECK(strstr((const char *)actual.data, "\tbt.l") == NULL);
	CHECK(strstr((const char *)actual.data, "\tbf.l") == NULL);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
	fixture_close(&fx);
}

/* Checks the calls, the returns, the frame instructions, movem and the adjustment of the stack pointer. */
static void
test_emit_control(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tjsr\tsym_g",
		"\tjsr\tsym_g+4",
		"\tjsr\t(%a0)",
		"\tjsr\t8(%a0)",
		"\tjsr\t__m68k_read_tp",
		"\tadda.l\t#sym_d@TLSLE, %a1",
		"\tadda.l\t#sym_d@TLSLE+4, %a1",
		"\tadda.l\t#sym_d@TLSLE-4, %a1",
		"\tbsr.l\tsym_g",
		"\tlink.w\t%a6, #-8",
		"\tlink.w\t%a6, #0",
		"\tlink.w\t%a6, #-32768",
		"\tlink.l\t%a6, #-32772",
		"\tlink.l\t%a6, #-100000",
		"\tunlk\t%a6",
		"\tmovem.l\t%d2-%d7/%a2-%a5, -40(%a6)",
		"\tmovem.l\t-40(%a6), %d2-%d7/%a2-%a5",
		"\tmovem.l\t%d3, -4(%a6)",
		"\tmovem.l\t%d2/%a3, -8(%a6)",
		"\tmovem.l\t-8(%a6), %d2/%a3",
		"\tmovem.l\t%d2-%d3, -8(%a6)",
		"\tmovem.l\t%d0/%d2/%d4, -12(%a6)",
		"\tmovem.l\t%a2, -4(%a6)",
		"\tmovem.l\t%d7/%a2-%a4, -16(%a6)",
		"\tmovem.l\t%a0, -4(%a6)",
		"\tmovem.l\t%d7/%a0, -8(%a6)",
		"\tmovem.l\t%d0-%d1, -8(%a6)",
		"\tmovem.l\t%d0-%d7/%a0-%a6, -60(%a6)",
		"\tsuba.l\t#8, %sp",
		"\tadda.l\t#8, %sp",
		"\tadda.l\t#0, %sp",
		"\tbra.l\t.L@.1",
		".L@.1:",
		"\tbeq.l\t.L@.0",
		"\trts",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct cg_inst *inst;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* Calls: a symbol, a symbol with an addend (the symbol is written as an address, without #), memory through an address register. */
	inst = cg_append(block, M68K_JSR, 3, NULL);
	inst->op[0] = cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL);
	inst->op[1] = imm(0);
	inst->op[2] = imm(0);
	inst = cg_append(block, M68K_JSR, 3, NULL);
	inst->op[0] = cg_opd_sym(fx.call_symbol + 1, 4, CG_REF_CALL);
	inst->op[1] = imm(8);
	inst->op[2] = imm(0);
	inst = cg_append(block, M68K_JSR, 3, NULL);
	inst->op[0] = mem(M68K_A0, 0, 4);
	inst->op[1] = imm(0);
	inst->op[2] = imm(1);
	inst = cg_append(block, M68K_JSR, 3, NULL);
	inst->op[0] = mem(M68K_A0, 8, 4);
	inst->op[1] = imm(0);
	inst->op[2] = imm(0);

	/* The call that reads the thread pointer names a function no symbol stands for: a memory operand of no symbol and the local-exec kind; the offset of a thread-local symbol is an immediate with the modifier before the addend. */
	inst = cg_append(block, M68K_JSR, 3, NULL);
	inst->op[0] = mem(CG_REG_NONE, 0, 4);
	inst->op[0].u.mem.ref = CG_REF_TLS_LE;
	inst->op[1] = imm(0);
	inst->op[2] = imm(0);
	add2(block, M68K_ADD, cg_opd_sym(fx.data_symbol + 1, 0, CG_REF_TLS_LE), reg4(M68K_A1));
	add2(block, M68K_ADD, cg_opd_sym(fx.data_symbol + 1, 4, CG_REF_TLS_LE), reg4(M68K_A1));
	add2(block, M68K_ADD, cg_opd_sym(fx.data_symbol + 1, -4, CG_REF_TLS_LE), reg4(M68K_A1));
	add1(block, M68K_BSR, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL));

	/* The frame: the word form up to 32 KiB, the long form beyond. */
	add2(block, M68K_LINK, reg4(M68K_A6), imm(-8));
	add2(block, M68K_LINK, reg4(M68K_A6), imm(0));
	add2(block, M68K_LINK, reg4(M68K_A6), imm(-32768));
	add2(block, M68K_LINK, reg4(M68K_A6), imm(-32772));
	add2(block, M68K_LINK, reg4(M68K_A6), imm(-100000));
	add1(block, M68K_UNLK, reg4(M68K_A6));

	/* movem: the registers of the mask in the order d0..d7, a0..a7, runs of two or more as a range. */
	add2(block, M68K_MOVEM, imm(0x3cfc), mem(M68K_A6, -40, 4));
	add2(block, M68K_MOVEM, mem(M68K_A6, -40, 4), imm(0x3cfc));
	add2(block, M68K_MOVEM, imm(0x8), mem(M68K_A6, -4, 4));
	add2(block, M68K_MOVEM, imm(0x804), mem(M68K_A6, -8, 4));
	add2(block, M68K_MOVEM, mem(M68K_A6, -8, 4), imm(0x804));
	add2(block, M68K_MOVEM, imm(0xc), mem(M68K_A6, -8, 4));
	add2(block, M68K_MOVEM, imm(0x15), mem(M68K_A6, -12, 4));
	add2(block, M68K_MOVEM, imm(0x400), mem(M68K_A6, -4, 4));
	add2(block, M68K_MOVEM, imm(0x1c80), mem(M68K_A6, -16, 4));
	add2(block, M68K_MOVEM, imm(0x100), mem(M68K_A6, -4, 4));
	add2(block, M68K_MOVEM, imm(0x180), mem(M68K_A6, -8, 4));
	add2(block, M68K_MOVEM, imm(0x3), mem(M68K_A6, -8, 4));
	add2(block, M68K_MOVEM, imm(0x7fff), mem(M68K_A6, -60, 4));

	/* The adjustment of the stack pointer, which sets no flag in either direction. */
	add1(block, M68K_SP_ADJUST, imm(-8));
	add1(block, M68K_SP_ADJUST, imm(8));
	add1(block, M68K_SP_ADJUST, imm(0));
	add1(block, M68K_BRA, cg_opd_block(1));
	block = cg_block_new(&fx.func);
	add2(block, M68K_BCC, imm(M68K_CC_EQ), cg_opd_block(0));
	add1(block, M68K_RTS, imm(0));
	expect_text("control", &fx, expected);
	fixture_close(&fx);
}

/* Checks the register list of all sixteen registers: a7 is written as a7 (the decoder names it sp, so it is only assembled). */
static void
test_emit_movem_all(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tmovem.l\t%d0-%d7/%a0-%a7, -64(%a6)",
		"\tmovem.l\t-64(%a6), %d0-%d7/%a0-%a7",
		"\trts",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVEM, imm(0xffff), mem(M68K_A6, -64, 4));
	add2(block, M68K_MOVEM, mem(M68K_A6, -64, 4), imm(0xffff));
	add1(block, M68K_RTS, imm(0));
	expect_text_with("movem all", &fx, expected, 0);
	fixture_close(&fx);
}

/* Checks the symbols: the address as a value, memory at a symbol, an addend of either sign. */
static void
test_emit_symbols(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tmove.l\t#sym_d, %d0",
		"\tmove.l\t#sym_d+4, %d0",
		"\tmove.l\t#sym_d-4, %d0",
		"\tmove.l\t#sym_d+1, %d0",
		"\tmove.l\t#sym_d-1, %d0",
		"\tmovea.l\t#sym_d, %a0",
		"\tmove.l\tsym_d, %d0",
		"\tmove.l\tsym_d+8, %d0",
		"\tmove.b\t%d0, sym_d-2",
		"\tlea\tsym_d, %a0",
		"\tlea\tsym_d+8, %a0",
		"\tmove.l\t#sym_g, %d0",
		"\tmove.l\t(sym_d,%a0), %d0",
		"\tmove.l\t(sym_d+4,%a0,%d1.l*4), %d0",
		"\trts",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	uint32_t data;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	data = fx.data_symbol + 1;

	/* The address of a symbol used as a value is an immediate, with its addend. */
	add2(block, M68K_MOVE, cg_opd_sym(data, 0, CG_REF_PCREL), reg4(M68K_D0));
	add2(block, M68K_MOVE, cg_opd_sym(data, 4, CG_REF_PCREL), reg4(M68K_D0));
	add2(block, M68K_MOVE, cg_opd_sym(data, -4, CG_REF_PCREL), reg4(M68K_D0));
	add2(block, M68K_MOVE, cg_opd_sym(data, 1, CG_REF_PCREL), reg4(M68K_D0));
	add2(block, M68K_MOVE, cg_opd_sym(data, -1, CG_REF_PCREL), reg4(M68K_D0));
	add2(block, M68K_MOVE, cg_opd_sym(data, 0, CG_REF_PCREL), reg4(M68K_A0));

	/* Memory at a symbol is an absolute address with the displacement as its addend. */
	add2(block, M68K_MOVE, cg_opd_symmem(data, 0, CG_REF_PCREL, 4), reg4(M68K_D0));
	add2(block, M68K_MOVE, cg_opd_symmem(data, 8, CG_REF_PCREL, 4), reg4(M68K_D0));
	add2(block, M68K_MOVE, reg(M68K_D0, 1), cg_opd_symmem(data, -2, CG_REF_PCREL, 1));
	add2(block, M68K_LEA, cg_opd_symmem(data, 0, CG_REF_PCREL, 4), reg4(M68K_A0));
	add2(block, M68K_LEA, cg_opd_symmem(data, 8, CG_REF_PCREL, 4), reg4(M68K_A0));
	add2(block, M68K_MOVE, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_PCREL), reg4(M68K_D0));
	add2(block, M68K_MOVE, with_base(cg_opd_symmem(data, 0, CG_REF_PCREL, 4), M68K_A0, CG_REG_NONE), reg4(M68K_D0));
	add2(block, M68K_MOVE, with_base(cg_opd_symmem(data, 4, CG_REF_PCREL, 4), M68K_A0, M68K_D1), reg4(M68K_D0));
	add1(block, M68K_RTS, imm(0));
	expect_text("symbols", &fx, expected);
	fixture_close(&fx);
}

/* Checks the floating point instructions, in the forms the lowering writes. */
static void
test_emit_float(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tfmove.d\t-8(%a6), %fp0",
		"\tfmove.s\t4(%a0), %fp1",
		"\tfmove.d\t%fp0, -8(%a6)",
		"\tfmove.s\t%fp1, (%a0)",
		"\tfmove.l\t%d0, %fp0",
		"\tfmove.l\t%fp0, %d0",
		"\tfmove.l\t#5, %fp0",
		"\tfmove.x\t%fp1, %fp0",
		"\tfmove.x\t%fp7, %fp0",
		"\tfmove.d\t%fp7, -8(%a6)",
		"\tfmove.b\t-8(%a6), %fp0",
		"\tfmove.w\t-8(%a6), %fp0",
		"\tfmove.b\t%d0, %fp0",
		"\tfmove.w\t%d0, %fp0",
		"\tfmove.l\t%fpcr, %d0",
		"\tfmove.l\t%d0, %fpcr",
		"\tfadd.d\t-8(%a6), %fp0",
		"\tfsub.s\t-8(%a6), %fp0",
		"\tfmul.x\t%fp1, %fp0",
		"\tfdiv.d\t(%a0), %fp0",
		"\tfadd.l\t%d0, %fp0",
		"\tfneg.x\t%fp0, %fp0",
		"\tfcmp.d\t-8(%a6), %fp0",
		"\tfcmp.l\t#-5, %fp0",
		"\tfcmp.s\t-8(%a6), %fp0",
		"\tfseq\t%d0",
		"\tfsogt\t%d0",
		"\tfsoge\t%d0",
		"\tfsolt\t%d0",
		"\tfsole\t%d0",
		"\tfsne\t%d0",
		"\tfsf\t%d0",
		"\tfst\t%d0",
		"\tfssne\t%d0",
		"\tfsseq\t%d0",
		"\tfbeq.l\t.L@.1",
		"\tfbolt.l\t.L@.1",
		"\tfbne.l\t.L@.1",
		"\tfbsf.l\t.L@.1",
		".L@.1:",
		"\trts",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* Moves: memory of 8 is a double and of 4 a single; a data register or an immediate is a long; two registers are extended. */
	add2(block, M68K_FMOVE, mem(M68K_A6, -8, 8), reg4(M68K_FP0));
	add2(block, M68K_FMOVE, mem(M68K_A0, 4, 4), reg4(M68K_FP1));
	add2(block, M68K_FMOVE, reg4(M68K_FP0), mem(M68K_A6, -8, 8));
	add2(block, M68K_FMOVE, reg4(M68K_FP1), mem(M68K_A0, 0, 4));
	add2(block, M68K_FMOVE, reg4(M68K_D0), reg4(M68K_FP0));
	add2(block, M68K_FMOVE, reg4(M68K_FP0), reg4(M68K_D0));
	add2(block, M68K_FMOVE, imm(5), reg4(M68K_FP0));
	add2(block, M68K_FMOVE, reg4(M68K_FP1), reg4(M68K_FP0));
	add2(block, M68K_FMOVE, reg4(M68K_FP7), reg4(M68K_FP0));
	add2(block, M68K_FMOVE, reg4(M68K_FP7), mem(M68K_A6, -8, 8));
	add2(block, M68K_FMOVE, mem(M68K_A6, -8, 1), reg4(M68K_FP0));
	add2(block, M68K_FMOVE, mem(M68K_A6, -8, 2), reg4(M68K_FP0));
	add2(block, M68K_FMOVE, reg(M68K_D0, 1), reg4(M68K_FP0));
	add2(block, M68K_FMOVE, reg(M68K_D0, 2), reg4(M68K_FP0));
	add2(block, M68K_FMOVE_FPCR, reg4(M68K_FPCR), reg4(M68K_D0));
	add2(block, M68K_FMOVE_FPCR, reg4(M68K_D0), reg4(M68K_FPCR));

	/* Arithmetic: fp0 = fp0 op source, the source memory, fp1 or a data register. */
	add2(block, M68K_FARITH, imm(M68K_FARITH_ADD), mem(M68K_A6, -8, 8));
	add2(block, M68K_FARITH, imm(M68K_FARITH_SUB), mem(M68K_A6, -8, 4));
	add2(block, M68K_FARITH, imm(M68K_FARITH_MUL), reg4(M68K_FP1));
	add2(block, M68K_FARITH, imm(M68K_FARITH_DIV), mem(M68K_A0, 0, 8));
	add2(block, M68K_FARITH, imm(M68K_FARITH_ADD), reg4(M68K_D0));
	cg_append(block, M68K_FNEG, 0, NULL);

	/* Comparison and the set and branch on the predicates. */
	add1(block, M68K_FCMP, mem(M68K_A6, -8, 8));
	add1(block, M68K_FCMP, imm(-5));
	add1(block, M68K_FCMP, mem(M68K_A6, -8, 4));
	add2(block, M68K_FSCC, imm(M68K_FCC_EQ), reg(M68K_D0, 1));
	add2(block, M68K_FSCC, imm(M68K_FCC_OGT), reg(M68K_D0, 1));
	add2(block, M68K_FSCC, imm(M68K_FCC_OGE), reg(M68K_D0, 1));
	add2(block, M68K_FSCC, imm(M68K_FCC_OLT), reg(M68K_D0, 1));
	add2(block, M68K_FSCC, imm(M68K_FCC_OLE), reg(M68K_D0, 1));
	add2(block, M68K_FSCC, imm(M68K_FCC_NE), reg(M68K_D0, 1));
	add2(block, M68K_FSCC, imm(0), reg(M68K_D0, 1));
	add2(block, M68K_FSCC, imm(15), reg(M68K_D0, 1));
	add2(block, M68K_FSCC, imm(30), reg(M68K_D0, 1));
	add2(block, M68K_FSCC, imm(17), reg(M68K_D0, 1));
	add2(block, M68K_FBCC, imm(M68K_FCC_EQ), cg_opd_block(1));
	add2(block, M68K_FBCC, imm(M68K_FCC_OLT), cg_opd_block(1));
	add2(block, M68K_FBCC, imm(M68K_FCC_NE), cg_opd_block(1));
	add2(block, M68K_FBCC, imm(16), cg_opd_block(1));
	block = cg_block_new(&fx.func);
	add1(block, M68K_RTS, imm(0));
	expect_text("float", &fx, expected);
	fixture_close(&fx);
}

/*
 * Checks the jump tables: the jump through the table, the table aligned to 4, and one entry per target, each
 * the distance from the table to its block.
 */
static void
test_emit_jump_table(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tcmp.l\t#2, %d0",
		"\tlea\t.L@.j0, %a0",
		"\tjmp\t(0,%a0,%d1.l*1)",
		"\t.p2align\t2",
		".L@.j0:",
		"\t.long\t.L@.1 - .L@.j0",
		"\t.long\t.L@.2 - .L@.j0",
		"\t.long\t.L@.1 - .L@.j0",
		".L@.1:",
		"\tlea\t.L@.j3, %a1",
		"\tjmp\t(0,%a1,%d2.l*1)",
		"\t.p2align\t2",
		".L@.j3:",
		"\t.long\t.L@.2 - .L@.j3",
		".L@.2:",
		"\trts",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);

	/* The first table: an instruction before the jump, three entries, and the label of the table after the jump. */
	block = cg_block_new(&fx.func);
	add2(block, M68K_CMP, imm(2), reg4(M68K_D0));
	add2(block, M68K_LEA, imm(0), reg4(M68K_A0));
	add2(block, M68K_JMP_TABLE, mem_indexed(M68K_A0, M68K_D1, 1, 0), imm(0));
	add1(block, M68K_JT_TARGET, cg_opd_block(1));
	add1(block, M68K_JT_TARGET, cg_opd_block(2));
	add1(block, M68K_JT_TARGET, cg_opd_block(1));

	/* The second: its number is written in the labels. */
	block = cg_block_new(&fx.func);
	add2(block, M68K_LEA, imm(3), reg4(M68K_A1));
	add2(block, M68K_JMP_TABLE, mem_indexed(M68K_A1, M68K_D2, 1, 0), imm(3));
	add1(block, M68K_JT_TARGET, cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add1(block, M68K_RTS, imm(0));

	/* The table is data after the jump, so the decoder is not run over it. */
	expect_text_with("jump table", &fx, expected, 0);
	fixture_close(&fx);
}

/* Checks the labels: every block has one, the entry block and an empty block too, in the order of the blocks. */
static void
test_emit_block_labels(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tbra.l\t.L@.2",
		".L@.1:",
		".L@.2:",
		"\tbra.l\t.L@.0",
		".L@.3:",
		"\trts",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf label;
	char expected_label[32];

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add1(block, M68K_BRA, cg_opd_block(2));
	cg_block_new(&fx.func);
	block = cg_block_new(&fx.func);
	add1(block, M68K_BRA, cg_opd_block(0));
	block = cg_block_new(&fx.func);
	add0(block, M68K_RTS);
	expect_text("block labels", &fx, expected);

	/* The label of a block and of a table are the ones the code generator's own functions write. */
	zc_buf_init(&label);
	cg_emit_block_label(&fx.module, fx.function_symbol, 7, &label);
	zc_buf_putc(&label, 0);
	sprintf(expected_label, ".L%u.7", (unsigned)fx.function_symbol);
	CHECK_STR((const char *)label.data, expected_label);
	zc_buf_reset(&label);
	cg_emit_local_label(&fx.module, fx.function_symbol, 'j', 1, &label);
	zc_buf_putc(&label, 0);
	sprintf(expected_label, ".L%u.j1", (unsigned)fx.function_symbol);
	CHECK_STR((const char *)label.data, expected_label);
	zc_buf_free(&label);
	fixture_close(&fx);
}

/*
 * Checks a frame whose slots lie more than 32 KiB below a6.
 *
 * A displacement from a6 is 16 bits and the encoder has no wider one without an index register, so the text
 * of such a function is written as it is and the assembler refuses the line with its message about 16 bits;
 * a slot within reach of the same function assembles.
 */
static void
test_emit_far_slot(void)
{
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf text;
	struct zc_diag diag;
	struct zc_obj obj;
	FILE *messages;
	char message[512];
	size_t length;
	uint32_t far_slot;
	uint32_t near_slot;
	int status;

	/* The first slot is 40000 bytes and is placed first, so the 4-byte slot after it is at -4 and the first at -40004. */
	fixture_open(&fx);
	far_slot = cg_slot_new(&fx.func, 40000, 4);
	near_slot = cg_slot_new(&fx.func, 4, 4);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, reg4(M68K_D0), cg_opd_slot(near_slot, 0, 4));
	add2(block, M68K_MOVE, reg4(M68K_D0), cg_opd_slot(far_slot, 0, 4));
	add1(block, M68K_RTS, imm(0));
	cg_func_compute_cfg(&fx.func, &m68k_cg_target_ops);
	m68k_finish_frame(&fx.func);
	zc_buf_init(&text);
	m68k_emit_body(&fx.func, &fx.module, &text);
	zc_buf_putc(&text, 0);

	/* The text names both slots with their distance from a6 and links the whole frame. */
	CHECK(strstr((const char *)text.data, "\tlink.l\t%a6, #-40004\n") != NULL);
	CHECK(strstr((const char *)text.data, "\tmove.l\t%d0, -4(%a6)\n") != NULL);
	CHECK(strstr((const char *)text.data, "\tmove.l\t%d0, -40004(%a6)\n") != NULL);

	/* The assembler says why it cannot assemble it, in its own words, and makes no object. */
	messages = tmpfile();
	CHECK(messages != NULL);
	if (messages != NULL) {
		zc_diag_init(&diag, "test_m68k_emit", messages);
		zc_obj_init(&obj, &zc_target_m68k);
		status = as_assemble("far.s", (const char *)text.data, strlen((const char *)text.data), &zc_target_m68k, &obj, &diag);
		CHECK(status != 0);
		CHECK(diag.error_count >= 1);
		rewind(messages);
		length = fread(message, 1, sizeof(message) - 1, messages);
		message[length] = '\0';
		CHECK(strstr(message, "16 bits") != NULL);
		zc_obj_free(&obj);
		fclose(messages);
	}

	zc_buf_free(&text);
	fixture_close(&fx);
}

/* Reads the size of the frame from the text of a function: the amount of the first link; -1 when there is none. */
static long
frame_size_in_text(
	const char *text)
{
	const char *cursor;

	/* The prologue is the first instruction of the function after its label. */
	cursor = strstr(text, "\tlink.");
	if (cursor == NULL)
		return -1;

	/* The text is "link.w<tab>%a6, #-N" or "link.l<tab>%a6, #-N". */
	cursor = strstr(cursor, "#-");
	if (cursor == NULL)
		return 0;

	return strtol(cursor + 2, NULL, 10);
}

/*
 * Compiles every function of an IR text through lowering, allocation, frame layout and emission, and checks the
 * text: it assembles, every instruction decodes, the prologue and the epilogue are where the layout puts them,
 * and the frame is a multiple of 4.
 */
static void
check_compiled(
	const char *name,
	const char *const *lines,
	int decode,
	int soft,
	const char *const *required)
{
	struct zc_diag diag;
	struct ir_module module;
	struct zc_buf ir_text;
	struct zc_buf text;
	size_t number;
	long frame;
	int status;

	/* Reads the IR text into a module of the target. */
	zc_diag_init(&diag, "test_m68k_emit", stderr);
	ir_module_init(&module, &zc_target_m68k, &diag);
	module.features = zc_target_m68k.default_features & ~ZC_FEAT_SOFT_FLOAT;
	if (soft)
		module.features |= ZC_FEAT_SOFT_FLOAT;

	zc_buf_init(&ir_text);
	for (number = 0;
	     lines[number] != NULL;
	     number++) {
		zc_buf_puts(&ir_text, lines[number]);
		zc_buf_putc(&ir_text, '\n');
	}

	status = ir_parse((const char *)ir_text.data, ir_text.length, "case.ir", &module);
	CHECK_I64(status, 0);
	zc_buf_free(&ir_text);
	if (status != 0) {
		ir_module_free(&module);
		return;
	}

	/* Compiles it with the code generator of the target. */
	zc_buf_init(&text);
	status = cg_compile_with(&module, &m68k_cg_target_ops, 0, &text, &diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&text, 0);
	if (status == 0) {
		/* The text assembles and every instruction of it decodes. */
		check_assembles(name, (const char *)text.data, decode);

		/* The function starts with the frame pointer chain and ends with the return. */
		CHECK(strstr((const char *)text.data, "\tlink.") != NULL);
		CHECK(strstr((const char *)text.data, "\tunlk\t%a6\n\trts\n") != NULL);

		/* The frame keeps a7 a multiple of 4. */
		frame = frame_size_in_text((const char *)text.data);
		CHECK(frame >= 0);
		CHECK_I64(frame % 4, 0);

		/* A function of software floating point has no floating point instruction. */
		if (soft)
			CHECK(strstr((const char *)text.data, "\tf") == NULL);

		/* The lines a case names are in the text. */
		for (number = 0;
		     required != NULL && required[number] != NULL;
		     number++) {
			CHECK(strstr((const char *)text.data, required[number]) != NULL);
			if (strstr((const char *)text.data, required[number]) == NULL)
				printf("  in case %s: missing \"%s\"\n%s\n", name, required[number], (const char *)text.data);
		}
	}

	zc_buf_free(&text);
	ir_module_free(&module);
}

/* Compiles whole functions: a leaf, a call, a function that spills, a stack allocation, a table switch, a struct result, 64-bit integers and the moves of floating point values. */
static void
test_emit_compiled_functions(void)
{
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
	static const char *const call_ir[] = {
		"declare func $sym_g",
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = call.i32 $sym_g(i32 v1)",
		"  v3 = add.i32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const tls_ir[] = {
		"object $t size 16 align 4 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t+8",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const tls_required[] = {
		"\tjsr\t__m68k_read_tp\n",
		"\tadda.l\t#t@TLSLE+8, %a",
		NULL
	};
	static const char *const call_required[] = {
		"\tjsr\tsym_g\n",
		"\tmovem.l\t%d2, -4(%a6)\n",
		"\tmovem.l\t-4(%a6), %d2\n",
		NULL
	};
	static const char *const spill_ir[] = {
		"declare func $sym_g",
		"func $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6) -> i32 {",
		"b0:",
		"  v7 = call.i32 $sym_g()",
		"  v8 = add.i32 v7, v1",
		"  v9 = add.i32 v8, v2",
		"  v10 = add.i32 v9, v3",
		"  v11 = add.i32 v10, v4",
		"  v12 = add.i32 v11, v5",
		"  v13 = add.i32 v12, v6",
		"  ret v13",
		"}",
		NULL
	};
	static const char *const spill_required[] = {
		"\tmovem.l\t%d6, -",
		"\tmovem.l\t-",
		NULL
	};
	static const char *const alloca_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = alloca v1 align 4",
		"  v3 = alloca 40 align 4",
		"  v4 = stacksave",
		"  stackrestore v4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const alloca_required[] = {
		"\tmove.l\t%sp, %d",
		"\tmovea.l\t%d",
		NULL
	};
	static const char *const switch_ir[] = {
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
	static const char *const switch_required[] = {
		"\t.p2align\t2\n",
		"\t.long\t.L",
		" - .L",
		"\tjmp\t(0,%a",
		NULL
	};
	static const char *const struct_ir[] = {
		"agg A0 size 12 align 4",
		"func $f global (i32 v1) -> blk A0 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const pair_ir[] = {
		"declare func $sym_g",
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = add.i64 v1, v2",
		"  v4 = call.i64 $sym_g(i64 v3)",
		"  v5 = sub.i64 v4, v1",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const pair_required[] = {
		"\taddx.l\t",
		"\tsubx.l\t",
		NULL
	};
	static const char *const hard_ir[] = {
		"func $f global (f64 v1, f32 v2) -> f64 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const hard_required[] = {
		"\tfmove.d\t",
		"%fp0\n",
		NULL
	};
	static const char *const soft_ir[] = {
		"func $f global (f64 v1, f32 v2) -> f64 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};

	/* A leaf needs no frame beyond its slots, and a function that calls saves what it keeps across the call. */
	check_compiled("leaf", leaf_ir, 1, 0, NULL);
	check_compiled("call", call_ir, 1, 0, call_required);
	check_compiled("thread-local", tls_ir, 0, 0, tls_required);
	check_compiled("spill", spill_ir, 1, 0, spill_required);
	check_compiled("alloca", alloca_ir, 1, 0, alloca_required);
	check_compiled("struct result", struct_ir, 1, 0, NULL);
	check_compiled("pair", pair_ir, 1, 0, pair_required);

	/* The table switch writes data after its jump, so the decoder is not run over it. */
	check_compiled("switch", switch_ir, 0, 0, switch_required);

	/* Hardware floating point moves a double to fp0 for the return; software floating point has no floating point instruction. */
	check_compiled("hard float", hard_ir, 1, 0, hard_required);
	check_compiled("soft float", soft_ir, 1, 1, NULL);
}

/* The C objects the register-name test declares: every spelling of a register the assembler knows, as a symbol. */
static const char *const register_named_objects[] = {
	"a0", "a1", "a3", "d0", "sp", "fp", "pc", "fp0", "fpcr"
};

/*
 * Tells how many times an instruction line of the text uses a name as a bare operand: not after a '%' (that is a
 * register) and not inside a longer word.
 */
static unsigned
count_bare_operands(
	const char *text,
	const char *name)
{
	const char *cursor;
	const char *found;
	size_t length;
	size_t line_length;
	unsigned count;
	char before;
	char after;

	/* Walks the instruction lines: a tab, then a name that does not start with a dot. */
	length = strlen(name);
	count = 0;
	cursor = text;
	while (*cursor != '\0') {
		line_length = strcspn(cursor, "\n");
		if (cursor[0] == '\t' && cursor[1] != '.') {
			/* Looks at every place the name stands in the operands of the line. */
			found = cursor;
			while (found < cursor + line_length) {
				found = memchr(found, name[0], (size_t)(cursor + line_length - found));
				if (found == NULL)
					break;
				if ((size_t)(cursor + line_length - found) >= length && memcmp(found, name, length) == 0) {
					before = found[-1];
					after = found[length];
					if (before != '%' && !(before >= 'a' && before <= 'z') && !(before >= '0' && before <= '9') && before != '_' &&
					    !(after >= 'a' && after <= 'z') && !(after >= '0' && after <= '9') && after != '_' && after != '.')
						count++;
				}
				found++;
			}
		}
		cursor += line_length;
		if (*cursor == '\n')
			cursor++;
	}

	/* Succeeded: the number of uses. */
	return count;
}

/*
 * Counts the relocations of the code section that name a symbol.
 */
static unsigned
count_relocations_against(
	const struct zc_obj *obj,
	const char *name)
{
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	uint32_t section_index;
	size_t index;
	unsigned count;

	/* Finds the code section. */
	section_index = zc_obj_find_section(obj, ".text");
	if (section_index == ZC_OBJ_NONE)
		return 0;

	/* Counts the relocations against the symbol. */
	section = zc_obj_section_at(obj, section_index);
	count = 0;
	for (index = 0;
	     index < section->relocs.count;
	     index++) {
		reloc = zc_vec_at(&section->relocs, index);
		symbol = zc_obj_symbol_at(obj, reloc->symbol);
		if (strcmp(symbol->name, name) == 0)
			count++;
	}

	/* Succeeded: the number of relocations. */
	return count;
}

/*
 * Compiles a function that reads and writes objects named like registers, at one optimization level, and checks that the
 * assembler makes one relocation for every use of a name: a name without '%' is a symbol, never a register (so no movea,
 * and no operand of the wrong kind).
 */
static void
check_register_named_symbols(
	int optimize)
{
	static const char *const ir_lines[] = {
		"declare object $a0",
		"declare object $a1",
		"declare object $a3",
		"declare object $d0",
		"declare object $sp",
		"declare object $fp",
		"declare object $pc",
		"declare object $fp0",
		"declare object $fpcr",
		"func $f global (i16 v1, i8 v2, i32 v3) -> i32 {",
		"b0:",
		"  v10 = globaladdr $a3",
		"  store.i16 [v10+0], v1 align 2",
		"  v11 = globaladdr $a1",
		"  store.i8 [v11+0], v2 align 1",
		"  v12 = globaladdr $a1",
		"  v13 = load.i8 [v12+0] align 1",
		"  v14 = zext.i32.i8 v13",
		"  v15 = globaladdr $a0",
		"  store.i32 [v15+0], -1 align 4",
		"  v16 = globaladdr $a0",
		"  v17 = load.i32 [v16+0] align 4",
		"  v18 = add.i32 v14, v17",
		"  v19 = globaladdr $d0",
		"  v20 = load.i32 [v19+0] align 4",
		"  v21 = add.i32 v18, v20",
		"  v22 = globaladdr $sp",
		"  v23 = load.i32 [v22+0] align 4",
		"  v24 = add.i32 v21, v23",
		"  v25 = globaladdr $fp",
		"  v26 = load.i32 [v25+0] align 4",
		"  v27 = add.i32 v24, v26",
		"  v28 = globaladdr $pc",
		"  v29 = load.i32 [v28+0] align 4",
		"  v30 = add.i32 v27, v29",
		"  v31 = globaladdr $fp0",
		"  v32 = load.i32 [v31+0] align 4",
		"  v33 = add.i32 v30, v32",
		"  v34 = globaladdr $fpcr",
		"  store.i32 [v34+0], v3 align 4",
		"  v35 = globaladdr $fpcr",
		"  v36 = load.i32 [v35+0] align 4",
		"  v37 = add.i32 v33, v36",
		"  ret v37",
		"}",
		NULL
	};
	struct zc_diag diag;
	struct ir_module module;
	struct zc_buf ir_text;
	struct zc_buf text;
	struct zc_buf source;
	struct zc_obj obj;
	const char *code;
	unsigned expected;
	unsigned found;
	size_t number;
	int status;

	/* Reads the IR text into a module of the target. */
	zc_diag_init(&diag, "test_m68k_emit", stderr);
	ir_module_init(&module, &zc_target_m68k, &diag);
	zc_buf_init(&ir_text);
	for (number = 0;
	     ir_lines[number] != NULL;
	     number++) {
		zc_buf_puts(&ir_text, ir_lines[number]);
		zc_buf_putc(&ir_text, '\n');
	}
	status = ir_parse((const char *)ir_text.data, ir_text.length, "case.ir", &module);
	CHECK_I64(status, 0);
	zc_buf_free(&ir_text);
	if (status != 0) {
		ir_module_free(&module);
		return;
	}

	/* Compiles it. */
	zc_buf_init(&text);
	status = cg_compile_with(&module, &m68k_cg_target_ops, optimize, &text, &diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&text, 0);
	if (status != 0) {
		zc_buf_free(&text);
		ir_module_free(&module);
		return;
	}
	code = (const char *)text.data;

	/* No address register is written to by a move: the objects are memory, and the function writes no address register. */
	CHECK(strstr(code, "\tmovea") == NULL);

	/* Assembles it. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "\t.text\n");
	zc_buf_puts(&source, code);
	zc_diag_init(&diag, "test_m68k_emit", stderr);
	zc_obj_init(&obj, &zc_target_m68k);
	status = as_assemble("emit.s", (const char *)source.data, source.length, &zc_target_m68k, &obj, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);
	if (status == 0) {
		/* Every use of a name in the text is a relocation against the symbol, and each name is used. */
		for (number = 0;
		     number < ZC_COUNTOF(register_named_objects);
		     number++) {
			expected = count_bare_operands(code, register_named_objects[number]);
			found = count_relocations_against(&obj, register_named_objects[number]);
			CHECK(expected >= 1);
			CHECK_U64(found, expected);
			if (found != expected || expected < 1)
				printf("  in case register named symbols at O%d: %s is used %u times, relocated %u times\n%s\n",
				       optimize, register_named_objects[number], expected, found, code);
		}
	}

	zc_obj_free(&obj);
	zc_buf_free(&source);
	zc_buf_free(&text);
	ir_module_free(&module);
}

/* Compiles objects named like registers (a0, d0, sp, fp0, fpcr...) at optimization 0 and 1: the assembler reads a name without '%' as a symbol. */
static void
test_emit_register_named_symbols(void)
{
	/* The two optimization levels pick different operand forms for the same objects. */
	check_register_named_symbols(0);
	check_register_named_symbols(1);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	check_register_names();
	test_emit_moves();
	test_emit_arithmetic();
	test_emit_conditions();
	test_emit_compare_and_swap();
	test_emit_control();
	test_emit_movem_all();
	test_emit_symbols();
	test_emit_float();
	test_emit_jump_table();
	test_emit_block_labels();
	test_emit_far_slot();
	test_emit_compiled_functions();
	test_emit_register_named_symbols();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_m68k_emit");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
