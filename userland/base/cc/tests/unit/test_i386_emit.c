/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the i386 assembly text.
 *
 * Each test builds a machine function by hand, writes it with
 * i386_emit_body and compares the text with lines written by hand from the
 * AT&T syntax: the source first, the destination last, a size suffix on the
 * mnemonic, a tab between the mnemonic and its operands.  The function under
 * test is the third symbol of its module (the two runtime functions come
 * first), so its labels are ".L@.<block>".  The register names are those of
 * the Intel manual's table of general registers by operand size.
 *
 * The text is also run through the assembler and the independent decoder: a
 * line with no symbol and no branch must decode to exactly the text written,
 * and the others to the same mnemonic, so a line that is spelled in a way the
 * assembler does not accept, or whose operands are in the wrong order, is
 * found without comparing bytes.  Whole functions are compiled from IR text
 * through lowering, allocation, frame layout and emission, and the text they
 * make is checked the same way, with the frame alignment read from the text.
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
#include "i386/i386.h"
#include "tests/i386dec.h"

/* The longest text of one line, and the most lines of one function the tests keep. */
#define LINE_MAX_TEXT		256
#define LINE_MAX_COUNT		256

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
 * The names of the general registers, [hardware number][1, 2, 4 bytes],
 * written out from the Intel manual's table of general registers by
 * operand size; a register with no byte form has none.
 */
static const char *const manual_names[8][3] = {
	{ "al", "ax", "eax" },
	{ "cl", "cx", "ecx" },
	{ "dl", "dx", "edx" },
	{ "bl", "bx", "ebx" },
	{ NULL, "sp", "esp" },
	{ NULL, "bp", "ebp" },
	{ NULL, "si", "esi" },
	{ NULL, "di", "edi" }
};

/* The condition suffixes by the 4-bit code of the Jcc and SETcc opcodes, from the Intel manual's table of conditions. */
static const char *const manual_conditions[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"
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
	/* The module of the i386 target and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_i386_emit", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_i386, &fx->diag);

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

/* Appends an instruction of two operands (destination first) to a block. */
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

/* Returns a register operand of 4 bytes. */
static struct cg_operand
reg4(
	cg_reg reg)
{
	return cg_opd_reg(reg, 4);
}

/* Returns an immediate operand. */
static struct cg_operand
imm(
	int64_t value)
{
	return cg_opd_imm(value, 4);
}

/* Returns a memory operand of 4 bytes at base plus displacement. */
static struct cg_operand
mem4(
	cg_reg base,
	int64_t disp)
{
	return cg_opd_mem(base, CG_REG_NONE, 1, disp, 4);
}

/* Returns the memory operand of a symbol that is also added to a base register and an index. */
static struct cg_operand
symmem_indexed(
	uint32_t symbol,
	int64_t disp,
	enum cg_sym_ref ref,
	cg_reg base,
	cg_reg index,
	unsigned scale)
{
	struct cg_operand operand;

	/* The operand of a symbol, with the registers added to it. */
	operand = cg_opd_symmem(symbol, disp, ref, 4);
	operand.u.mem.base = base;
	operand.u.mem.index = index;
	operand.u.mem.scale = scale;

	/* Succeeded: the operand. */
	return operand;
}

/*
 * Assembles text for i386 and decodes the code section it makes, instruction by instruction, with the
 * decoder written from the instruction set reference.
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
	zc_diag_init(&diag, "test_i386_emit", stderr);
	zc_obj_init(&obj, &zc_target_i386);
	status = as_assemble("emit.s", (const char *)source.data, source.length, &zc_target_i386, &obj, &diag);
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
			status = i386dec_decode(bytes + position, size - position, decoded, sizeof(decoded), &inst_length);

		CHECK_I64(status, 0);
		if (status != 0) {
			printf("  in case %s, line %u (%s): not decoded\n", name, line_count, line + 1);
			break;
		}

		position += inst_length;
		decoded_count++;

		/* A line that names a symbol or a label has a field the assembler leaves to the linker, so only its mnemonic is compared. */
		exact = 1;
		if (strstr(line, "sym_") != NULL || strstr(line, ".L") != NULL || strchr(line, '@') != NULL || strstr(line, "_GLOBAL_OFFSET_TABLE_") != NULL)
			exact = 0;

		/* A branch or a call has the distance to its target as its operand in the decoder's text. */
		if (line[1] == 'j' || strncmp(line + 1, "call", 4) == 0)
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
	i386_emit_body(&fx->func, &fx->module, &actual);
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

/* Checks the names of every general register at every size. */
static void
check_register_names(void)
{
	static const unsigned sizes[3] = { 1, 2, 4 };
	unsigned number;
	unsigned size_index;

	/* The eight general registers in the order of their hardware numbers, at the three sizes; only the first four have a byte form. */
	for (number = 0;
	     number < 8;
	     number++) {
		for (size_index = 0;
		     size_index < 3;
		     size_index++) {
			if (manual_names[number][size_index] == NULL)
				continue;

			CHECK_STR(i386_register_name(I386_EAX + number, sizes[size_index]), manual_names[number][size_index]);
		}
	}
}

/* Checks the moves, the extensions and lea over registers, immediates and memory. */
static void
test_emit_moves(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tmovl\t%ecx, %eax",
		"\tmovl\t%edi, %esi",
		"\tmovw\t%cx, %ax",
		"\tmovb\t%dl, %al",
		"\tmovb\t%bl, %cl",
		"\tmovl\t$-1, %eax",
		"\tmovl\t$2147483647, %edx",
		"\tmovl\t$0, %ecx",
		"\tmovl\t%eax, 8(%ebx)",
		"\tmovb\t%dl, 3(%ebx)",
		"\tmovw\t%cx, -2(%ebp)",
		"\tmovl\t-12(%ebp), %eax",
		"\tmovl\t$5, (%esp)",
		"\tmovl\t%ecx, 4(%esp)",
		"\tmovl\t%edx, (%eax,%ecx,2)",
		"\tmovl\t(,%ecx,4), %ebx",
		"\tmovl\t-100(%esi,%edi,8), %eax",
		"\tmovl\t4096, %eax",
		"\tmovzbl\t(%ebx), %eax",
		"\tmovzwl\t%cx, %eax",
		"\tmovzbl\t%dl, %esi",
		"\tmovsbl\t%dl, %eax",
		"\tmovswl\t%si, %ecx",
		"\tmovswl\t2(%ebp), %edx",
		"\tleal\t8(%ebx,%ecx,4), %eax",
		"\tleal\t16(%esp), %edx",
		"\tleal\t(%eax), %edi",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* Registers at the three sizes; the byte forms are the four that have them. */
	add2(block, I386_MOV, reg4(I386_EAX), reg4(I386_ECX));
	add2(block, I386_MOV, reg4(I386_ESI), reg4(I386_EDI));
	add2(block, I386_MOV, cg_opd_reg(I386_EAX, 2), cg_opd_reg(I386_ECX, 2));
	add2(block, I386_MOV, cg_opd_reg(I386_EAX, 1), cg_opd_reg(I386_EDX, 1));
	add2(block, I386_MOV, cg_opd_reg(I386_ECX, 1), cg_opd_reg(I386_EBX, 1));

	/* Immediates keep their sign and their size, and zero is a move, not an exclusive or (which would change the flags). */
	add2(block, I386_MOV, reg4(I386_EAX), imm(-1));
	add2(block, I386_MOV, reg4(I386_EDX), imm(2147483647));
	add2(block, I386_MOV, reg4(I386_ECX), imm(0));

	/* Stores and loads at the three sizes. */
	add2(block, I386_MOV, mem4(I386_EBX, 8), reg4(I386_EAX));
	add2(block, I386_MOV, cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 3, 1), cg_opd_reg(I386_EDX, 1));
	add2(block, I386_MOV, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -2, 2), cg_opd_reg(I386_ECX, 2));
	add2(block, I386_MOV, reg4(I386_EAX), mem4(I386_EBP, -12));
	add2(block, I386_MOV, mem4(I386_ESP, 0), imm(5));
	add2(block, I386_MOV, mem4(I386_ESP, 4), reg4(I386_ECX));

	/* An index, with and without a base, a scale of 1 to 8, and a plain address. */
	add2(block, I386_MOV, cg_opd_mem(I386_EAX, I386_ECX, 2, 0, 4), reg4(I386_EDX));
	add2(block, I386_MOV, reg4(I386_EBX), cg_opd_mem(CG_REG_NONE, I386_ECX, 4, 0, 4));
	add2(block, I386_MOV, reg4(I386_EAX), cg_opd_mem(I386_ESI, I386_EDI, 8, -100, 4));
	add2(block, I386_MOV, reg4(I386_EAX), cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 4096, 4));

	/* The extensions name both the size they read and the size they make. */
	add2(block, I386_MOVZX, reg4(I386_EAX), cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 0, 1));
	add2(block, I386_MOVZX, reg4(I386_EAX), cg_opd_reg(I386_ECX, 2));
	add2(block, I386_MOVZX, reg4(I386_ESI), cg_opd_reg(I386_EDX, 1));
	add2(block, I386_MOVSX, reg4(I386_EAX), cg_opd_reg(I386_EDX, 1));
	add2(block, I386_MOVSX, reg4(I386_ECX), cg_opd_reg(I386_ESI, 2));
	add2(block, I386_MOVSX, reg4(I386_EDX), cg_opd_mem(I386_EBP, CG_REG_NONE, 1, 2, 2));

	/* Load effective address. */
	add2(block, I386_LEA, reg4(I386_EAX), cg_opd_mem(I386_EBX, I386_ECX, 4, 8, 4));
	add2(block, I386_LEA, reg4(I386_EDX), mem4(I386_ESP, 16));
	add2(block, I386_LEA, reg4(I386_EDI), mem4(I386_EAX, 0));
	expect_text("moves", &fx, expected);
	fixture_close(&fx);
}

/* Checks the two-address arithmetic, the multiplies, the negations, the shifts, the division and the compares. */
static void
test_emit_arithmetic(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\taddl\t%ecx, %eax",
		"\taddl\t$4, %edx",
		"\taddl\t$-16, 8(%ebx)",
		"\tadcl\t%ecx, %eax",
		"\tadcl\t$0, %edx",
		"\tsubl\t%esi, %edi",
		"\tsubl\t$24, %esp",
		"\tsbbl\t%ecx, %eax",
		"\tsbbl\t-4(%ebp), %edx",
		"\tandl\t%ecx, %eax",
		"\tandl\t$-16, %esi",
		"\torl\t%edx, %ecx",
		"\torl\t$255, %eax",
		"\txorl\t%eax, %eax",
		"\txorl\t$-2147483648, %edx",
		"\tcmpl\t%ecx, %eax",
		"\tcmpl\t$10, %edx",
		"\tcmpl\t$1, -8(%ebp)",
		"\tcmpb\t$3, (%ebx)",
		"\tcmpl\t4(%ebx), %ecx",
		"\ttestl\t%eax, %eax",
		"\ttestl\t$255, %ecx",
		"\timull\t%ecx, %eax",
		"\timull\t8(%ebp), %edx",
		"\timull\t$12, %ecx, %eax",
		"\timull\t$-3, -4(%ebp), %edx",
		"\tmull\t%ecx",
		"\tmull\t8(%ebx)",
		"\tnegl\t%eax",
		"\tnotl\t%ecx",
		"\tnegl\t4(%ebx)",
		"\tshll\t$3, %eax",
		"\tshll\t%cl, %edx",
		"\tshrl\t$31, %ecx",
		"\tshrl\t%cl, %esi",
		"\tsarl\t$1, %edx",
		"\tsarl\t%cl, %eax",
		"\tshldl\t$5, %edx, %eax",
		"\tshrdl\t$27, %ecx, %esi",
		"\tcltd",
		"\tidivl\t%ecx",
		"\tdivl\t-8(%ebp)",
		"\tidivl\t%esi",
		"\taddb\t$1, 4(%ebx)",
		"\taddw\t$1, 4(%ebx)",
		"\tadcb\t$1, 4(%ebx)",
		"\tadcw\t$1, 4(%ebx)",
		"\tsubb\t$1, 4(%ebx)",
		"\tsubw\t$1, 4(%ebx)",
		"\tsbbb\t$1, 4(%ebx)",
		"\tsbbw\t$1, 4(%ebx)",
		"\tandb\t$1, 4(%ebx)",
		"\tandw\t$1, 4(%ebx)",
		"\torb\t$1, 4(%ebx)",
		"\torw\t$1, 4(%ebx)",
		"\txorb\t$1, 4(%ebx)",
		"\txorw\t$1, 4(%ebx)",
		"\tcmpb\t$1, 4(%ebx)",
		"\tcmpw\t$1, 4(%ebx)",
		"\ttestb\t$1, 4(%ebx)",
		"\ttestw\t$1, 4(%ebx)",
		NULL
	};
	static const uint32_t sized_opcodes[9] = {
		I386_ADD, I386_ADC, I386_SUB, I386_SBB, I386_AND, I386_OR, I386_XOR, I386_CMP, I386_TEST
	};
	unsigned sized_number;
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* Each two-address operation, with a register, an immediate and memory as the source, and memory as the destination. */
	add2(block, I386_ADD, reg4(I386_EAX), reg4(I386_ECX));
	add2(block, I386_ADD, reg4(I386_EDX), imm(4));
	add2(block, I386_ADD, mem4(I386_EBX, 8), imm(-16));
	add2(block, I386_ADC, reg4(I386_EAX), reg4(I386_ECX));
	add2(block, I386_ADC, reg4(I386_EDX), imm(0));
	add2(block, I386_SUB, reg4(I386_EDI), reg4(I386_ESI));
	add2(block, I386_SUB, reg4(I386_ESP), imm(24));
	add2(block, I386_SBB, reg4(I386_EAX), reg4(I386_ECX));
	add2(block, I386_SBB, reg4(I386_EDX), mem4(I386_EBP, -4));
	add2(block, I386_AND, reg4(I386_EAX), reg4(I386_ECX));
	add2(block, I386_AND, reg4(I386_ESI), imm(-16));
	add2(block, I386_OR, reg4(I386_ECX), reg4(I386_EDX));
	add2(block, I386_OR, reg4(I386_EAX), imm(255));
	add2(block, I386_XOR, reg4(I386_EAX), reg4(I386_EAX));
	add2(block, I386_XOR, reg4(I386_EDX), imm(-2147483647 - 1));

	/* Compares do not write their first operand; the size of a byte compare is the memory's. */
	add2(block, I386_CMP, reg4(I386_EAX), reg4(I386_ECX));
	add2(block, I386_CMP, reg4(I386_EDX), imm(10));
	add2(block, I386_CMP, mem4(I386_EBP, -8), imm(1));
	add2(block, I386_CMP, cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 0, 1), cg_opd_imm(3, 1));
	add2(block, I386_CMP, reg4(I386_ECX), mem4(I386_EBX, 4));
	add2(block, I386_TEST, reg4(I386_EAX), reg4(I386_EAX));
	add2(block, I386_TEST, reg4(I386_ECX), imm(255));

	/* Multiplies: two operands, three with the immediate first in the text, and the one-operand widening form. */
	add2(block, I386_IMUL2, reg4(I386_EAX), reg4(I386_ECX));
	add2(block, I386_IMUL2, reg4(I386_EDX), mem4(I386_EBP, 8));
	add3(block, I386_IMUL3, reg4(I386_EAX), reg4(I386_ECX), imm(12));
	add3(block, I386_IMUL3, reg4(I386_EDX), mem4(I386_EBP, -4), imm(-3));
	add1(block, I386_MUL1, reg4(I386_ECX));
	add1(block, I386_MUL1, mem4(I386_EBX, 8));

	/* One operand: negate and complement. */
	add1(block, I386_NEG, reg4(I386_EAX));
	add1(block, I386_NOT, reg4(I386_ECX));
	add1(block, I386_NEG, mem4(I386_EBX, 4));

	/* Shifts by a count in the instruction and by the count in cl. */
	add2(block, I386_SHL, reg4(I386_EAX), imm(3));
	add2(block, I386_SHL, reg4(I386_EDX), cg_opd_reg(I386_ECX, 1));
	add2(block, I386_SHR, reg4(I386_ECX), imm(31));
	add2(block, I386_SHR, reg4(I386_ESI), cg_opd_reg(I386_ECX, 1));
	add2(block, I386_SAR, reg4(I386_EDX), imm(1));
	add2(block, I386_SAR, reg4(I386_EAX), cg_opd_reg(I386_ECX, 1));

	/* Double shifts: the count comes first, then the source, then the destination. */
	add3(block, I386_SHLD, reg4(I386_EAX), reg4(I386_EDX), imm(5));
	add3(block, I386_SHRD, reg4(I386_ESI), reg4(I386_ECX), imm(27));

	/* Division: edx and eax are implicit and only the divisor is written. */
	add2(block, I386_CLTD, reg4(I386_EDX), reg4(I386_EAX));
	add3(block, I386_IDIV, reg4(I386_EAX), reg4(I386_EDX), reg4(I386_ECX));
	add3(block, I386_DIV, reg4(I386_EAX), reg4(I386_EDX), mem4(I386_EBP, -8));
	add3(block, I386_IDIV, reg4(I386_EAX), reg4(I386_EDX), reg4(I386_ESI));

	/* The size of the access is the destination's: a byte or a word of memory with an immediate that is a whole word. */
	for (sized_number = 0;
	     sized_number < 9;
	     sized_number++) {
		add2(block, sized_opcodes[sized_number], cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 4, 1), imm(1));
		add2(block, sized_opcodes[sized_number], cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 4, 2), imm(1));
	}

	expect_text("arithmetic", &fx, expected);
	fixture_close(&fx);
}

/* Checks every condition of set and of jump. */
static void
test_emit_conditions(void)
{
	char lines_text[16 + 16 + 4][64];
	const char *expected[16 + 16 + 4];
	struct emit_fixture fx;
	struct cg_block *block;
	unsigned condition;
	unsigned count;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	count = 0;

	/* The label of the first block. */
	strcpy(lines_text[count], ".L@.0:");
	expected[count] = lines_text[count];
	count++;

	/* A set of each condition into al, in the order of the condition codes. */
	for (condition = 0;
	     condition < 16;
	     condition++) {
		add2(block, I386_SETCC, cg_opd_reg(I386_EAX, 1), cg_opd_imm((int64_t)condition, 4));
		sprintf(lines_text[count], "\tset%s\t%%al", manual_conditions[condition]);
		expected[count] = lines_text[count];
		count++;
	}

	/* A jump on each condition to the block that follows. */
	for (condition = 0;
	     condition < 16;
	     condition++) {
		add2(block, I386_JCC, cg_opd_imm((int64_t)condition, 4), cg_opd_block(1));
		sprintf(lines_text[count], "\tj%s\t.L@.1", manual_conditions[condition]);
		expected[count] = lines_text[count];
		count++;
	}

	/* The unconditional jump and the label it reaches. */
	add1(block, I386_JMP, cg_opd_block(1));
	strcpy(lines_text[count], "\tjmp\t.L@.1");
	expected[count] = lines_text[count];
	count++;
	cg_block_new(&fx.func);
	strcpy(lines_text[count], ".L@.1:");
	expected[count] = lines_text[count];
	count++;
	expected[count] = NULL;
	expect_text("conditions", &fx, expected);
	fixture_close(&fx);
}

/* Checks the calls, the returns, push and pop, and the adjustment of esp. */
static void
test_emit_control(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tcall\tsym_g",
		"\tcall\tsym_g+8",
		"\tcall\tsym_g@PLT",
		"\tcall\t*%eax",
		"\tcall\t*8(%ebx)",
		"\tsubl\t$4, %esp",
		"\taddl\t$12, %esp",
		"\tpushl\t%ebp",
		"\tpushl\t$8",
		"\tpopl\t%ebp",
		"\tpopl\t%esi",
		"\tpushl\t-4(%ebp)",
		"\tret",
		"\tret\t$4",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* A direct call to a symbol the module defines or hides is plain, one that may be elsewhere goes through the procedure linkage table, and an indirect one has a star; the size of the argument area is not in the text. */
	add2(block, I386_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_PCREL), imm(16));
	add2(block, I386_CALL, cg_opd_sym(fx.call_symbol + 1, 8, CG_REF_PCREL), imm(16));
	add2(block, I386_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), imm(0));
	add2(block, I386_CALL, reg4(I386_EAX), imm(32));
	add2(block, I386_CALL, mem4(I386_EBX, 8), imm(16));

	/* The adjustment of esp is a subtract for a negative amount and an add for the rest. */
	add1(block, I386_SP_ADJUST, imm(-4));
	add1(block, I386_SP_ADJUST, imm(12));

	/* The stack operations take one word. */
	add1(block, I386_PUSH, reg4(I386_EBP));
	add1(block, I386_PUSH, imm(8));
	add1(block, I386_POP, reg4(I386_EBP));
	add1(block, I386_POP, reg4(I386_ESI));
	add1(block, I386_PUSH, mem4(I386_EBP, -4));

	/* The return that pops the hidden pointer names it. */
	add1(block, I386_RET, imm(0));
	add1(block, I386_RET_POP, imm(4));
	expect_text("control", &fx, expected);
	fixture_close(&fx);
}

/* Checks the forms of symbols: an address as a value, a memory operand on a symbol, and the table of the global offset. */
static void
test_emit_symbols(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tmovl\t$sym_d, %eax",
		"\tmovl\t$sym_d+8, %ecx",
		"\tmovl\t$sym_d-4, %edx",
		"\tmovl\t$sym_d+1, %edi",
		"\tmovl\t$sym_d-1, %esi",
		"\tmovl\tsym_d, %eax",
		"\tmovl\tsym_d+12, %ebx",
		"\tmovl\tsym_d-8, %esi",
		"\tmovl\t%eax, sym_d",
		"\tmovb\t%dl, sym_d+4",
		"\tmovl\t$7, sym_d+16",
		"\tmovl\tsym_d(,%ecx,4), %eax",
		"\tmovl\tsym_d+4(%ebx), %eax",
		"\tmovl\tsym_d+4(%ebx,%ecx,2), %edx",
		"\tleal\tsym_d+20, %eax",
		"\tmovl\tsym_d@GOT(%ebx), %eax",
		"\tcmpl\t$0, sym_d",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	uint32_t symbol;

	fixture_open(&fx);
	symbol = fx.data_symbol + 1;
	block = cg_block_new(&fx.func);

	/* The address of a symbol is an immediate, with its addend after the name and its sign. */
	add2(block, I386_MOV, reg4(I386_EAX), cg_opd_sym(symbol, 0, CG_REF_PCREL));
	add2(block, I386_MOV, reg4(I386_ECX), cg_opd_sym(symbol, 8, CG_REF_PCREL));
	add2(block, I386_MOV, reg4(I386_EDX), cg_opd_sym(symbol, -4, CG_REF_PCREL));
	add2(block, I386_MOV, reg4(I386_EDI), cg_opd_sym(symbol, 1, CG_REF_PCREL));
	add2(block, I386_MOV, reg4(I386_ESI), cg_opd_sym(symbol, -1, CG_REF_PCREL));

	/* A memory operand on a symbol is the address itself, and the displacement is its addend. */
	add2(block, I386_MOV, reg4(I386_EAX), cg_opd_symmem(symbol, 0, CG_REF_PCREL, 4));
	add2(block, I386_MOV, reg4(I386_EBX), cg_opd_symmem(symbol, 12, CG_REF_PCREL, 4));
	add2(block, I386_MOV, reg4(I386_ESI), cg_opd_symmem(symbol, -8, CG_REF_PCREL, 4));
	add2(block, I386_MOV, cg_opd_symmem(symbol, 0, CG_REF_PCREL, 4), reg4(I386_EAX));
	add2(block, I386_MOV, cg_opd_symmem(symbol, 4, CG_REF_PCREL, 1), cg_opd_reg(I386_EDX, 1));
	add2(block, I386_MOV, cg_opd_symmem(symbol, 16, CG_REF_PCREL, 4), imm(7));

	/* A symbol with registers added: an index alone, a base, and both. */
	add2(block, I386_MOV, reg4(I386_EAX), symmem_indexed(symbol, 0, CG_REF_PCREL, CG_REG_NONE, I386_ECX, 4));
	add2(block, I386_MOV, reg4(I386_EAX), symmem_indexed(symbol, 4, CG_REF_PCREL, I386_EBX, CG_REG_NONE, 1));
	add2(block, I386_MOV, reg4(I386_EDX), symmem_indexed(symbol, 4, CG_REF_PCREL, I386_EBX, I386_ECX, 2));
	add2(block, I386_LEA, reg4(I386_EAX), cg_opd_symmem(symbol, 20, CG_REF_PCREL, 4));

	/* The slot of the global offset table is read from the base register that holds its address. */
	add2(block, I386_MOV, reg4(I386_EAX), symmem_indexed(symbol, 0, CG_REF_GOT, I386_EBX, CG_REG_NONE, 1));
	add2(block, I386_CMP, cg_opd_symmem(symbol, 0, CG_REF_PCREL, 4), imm(0));
	expect_text("symbols", &fx, expected);
	fixture_close(&fx);
}

/* Checks the thread-local forms: the thread pointer is the word at %gs:0, a local-exec offset is a symbol with @NTPOFF added to a register, and an initial-exec offset is read by the symbol's absolute address with @INDNTPOFF. */
static void
test_emit_tls(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tmovl\t%gs:0, %eax",
		"\tleal\tsym_d@NTPOFF(%eax), %eax",
		"\tmovl\t%gs:0, %ecx",
		"\tleal\tsym_d@NTPOFF+8(%ecx), %ecx",
		"\tmovl\tsym_d@INDNTPOFF, %edx",
		"\tmovl\t%gs:0, %ebx",
		"\taddl\t%edx, %ebx",
		"\taddl\t$-4, %ebx",
		"\tmovl\t%gs:4, %esi",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct cg_operand thread_pointer;
	struct cg_operand place;
	uint32_t symbol;

	fixture_open(&fx);
	symbol = fx.data_symbol + 1;
	block = cg_block_new(&fx.func);

	/* The thread pointer: a thread-local reference that names no symbol. */
	thread_pointer = cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 0, 4);
	thread_pointer.u.mem.ref = CG_REF_TLS_LE;

	/* Local-exec: the offset of the symbol is added to the register that holds the thread pointer. */
	add2(block, I386_MOV, reg4(I386_EAX), thread_pointer);
	place = symmem_indexed(symbol, 0, CG_REF_TLS_LE, I386_EAX, CG_REG_NONE, 1);
	add2(block, I386_LEA, reg4(I386_EAX), place);
	add2(block, I386_MOV, reg4(I386_ECX), thread_pointer);
	place = symmem_indexed(symbol, 8, CG_REF_TLS_LE, I386_ECX, CG_REG_NONE, 1);
	add2(block, I386_LEA, reg4(I386_ECX), place);

	/* Initial-exec: the offset is read by the absolute address of the symbol's word and added to the thread pointer. */
	add2(block, I386_MOV, reg4(I386_EDX), cg_opd_symmem(symbol, 0, CG_REF_TLS_IE, 4));
	add2(block, I386_MOV, reg4(I386_EBX), thread_pointer);
	add2(block, I386_ADD, reg4(I386_EBX), reg4(I386_EDX));
	add2(block, I386_ADD, reg4(I386_EBX), imm(-4));

	/* A displacement from the thread pointer is written after the segment. */
	thread_pointer.u.mem.disp = 4;
	add2(block, I386_MOV, reg4(I386_ESI), thread_pointer);
	expect_text("thread-local", &fx, expected);
	fixture_close(&fx);
}

/* Checks the general-dynamic forms: the pair of a symbol is named from ebx as an index with no base (@TLSGD), and the call that finds the block is to ___tls_get_addr through the PLT. */
static void
test_emit_tls_general_dynamic(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tleal\tsym_d@TLSGD(,%ebx,1), %eax",
		"\tcall\t___tls_get_addr@PLT",
		"\tmovl\t%eax, %ecx",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct cg_operand place;
	struct cg_operand target;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* The lea: a symbol with ebx as its index and no base. */
	place = symmem_indexed(fx.data_symbol + 1, 0, CG_REF_TLS_GD, CG_REG_NONE, I386_EBX, 1);
	add2(block, I386_LEA, reg4(I386_EAX), place);

	/* The call: a memory operand that names no symbol, of the general-dynamic kind. */
	target = cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 0, 4);
	target.u.mem.ref = CG_REF_TLS_GD;
	add2(block, I386_CALL, target, imm(0));
	add2(block, I386_MOV, reg4(I386_ECX), reg4(I386_EAX));
	expect_text("general-dynamic", &fx, expected);
	fixture_close(&fx);
}

/* Checks the x87 instructions in the forms the code generator writes them. */
static void
test_emit_x87(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tflds\t-8(%ebp)",
		"\tfldl\t-16(%ebp)",
		"\tfstps\t-8(%ebp)",
		"\tfstpl\t-16(%ebp)",
		"\tfilds\t-2(%ebp)",
		"\tfildl\t-4(%ebp)",
		"\tfildll\t-8(%ebp)",
		"\tfistps\t-2(%ebp)",
		"\tfistpl\t-4(%ebp)",
		"\tfistpll\t-8(%ebp)",
		"\tfadds\t8(%ebx)",
		"\tfaddl\t8(%ebx)",
		"\tfsubs\t-8(%ebp)",
		"\tfsubl\t-8(%ebp)",
		"\tfmuls\t-8(%ebp)",
		"\tfmull\t-8(%ebp)",
		"\tfdivs\t-8(%ebp)",
		"\tfdivl\t-8(%ebp)",
		"\tfchs",
		"\tfucompp",
		"\tfnstsw\t%ax",
		"\tsahf",
		"\tfucomip\t%st(1), %st",
		"\tfstp\t%st(0)",
		"\tfnstcw\t-2(%ebp)",
		"\tfldcw\t-4(%ebp)",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* Loads and stores of a float and a double: the suffix is the size of the memory. */
	add2(block, I386_FLD, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -8, 4), imm(4));
	add2(block, I386_FLD, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -16, 8), imm(8));
	add2(block, I386_FSTP, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -8, 4), imm(4));
	add2(block, I386_FSTP, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -16, 8), imm(8));

	/* Integer loads and stores of a word, a long and a quad. */
	add2(block, I386_FILD, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -2, 2), imm(2));
	add2(block, I386_FILD, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -4, 4), imm(4));
	add2(block, I386_FILD, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -8, 8), imm(8));
	add2(block, I386_FISTP, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -2, 2), imm(2));
	add2(block, I386_FISTP, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -4, 4), imm(4));
	add2(block, I386_FISTP, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -8, 8), imm(8));

	/* The arithmetic: the operation is the first operand, the memory the second. */
	add3(block, I386_FARITH, imm(I386_FARITH_ADD), cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 8, 4), imm(4));
	add3(block, I386_FARITH, imm(I386_FARITH_ADD), cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 8, 8), imm(8));
	add3(block, I386_FARITH, imm(I386_FARITH_SUB), cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -8, 4), imm(4));
	add3(block, I386_FARITH, imm(I386_FARITH_SUB), cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -8, 8), imm(8));
	add3(block, I386_FARITH, imm(I386_FARITH_MUL), cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -8, 4), imm(4));
	add3(block, I386_FARITH, imm(I386_FARITH_MUL), cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -8, 8), imm(8));
	add3(block, I386_FARITH, imm(I386_FARITH_DIV), cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -8, 4), imm(4));
	add3(block, I386_FARITH, imm(I386_FARITH_DIV), cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -8, 8), imm(8));

	/* The instructions with no operand in the text. */
	add0(block, I386_FCHS);
	add0(block, I386_FUCOMPP);
	add1(block, I386_FNSTSW_AX, cg_opd_reg(I386_EAX, 2));
	add1(block, I386_SAHF, cg_opd_reg(I386_EAX, 2));
	add1(block, I386_FUCOMIP, imm(1));
	add0(block, I386_FPOP);
	add1(block, I386_FNSTCW, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -2, 2));
	add1(block, I386_FLDCW, cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -4, 2));

	expect_text_with("x87", &fx, expected, 0);
	fixture_close(&fx);
}

/* Checks the instructions of the atomic operations in the forms their operands have. */
static void
test_emit_atomic(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\txchgl\t%ecx, (%ebx)",
		"\tlock xaddl\t%edx, 4(%ebx)",
		"\tlock cmpxchgl\t%ecx, (%ebx)",
		"\tlock cmpxchg8b\t8(%ebx)",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* The register is the source and the memory the destination; the expected value of the compare is in eax and is not written. */
	add2(block, I386_XCHG, reg4(I386_ECX), mem4(I386_EBX, 0));
	add2(block, I386_LOCK_XADD, reg4(I386_EDX), mem4(I386_EBX, 4));
	add3(block, I386_LOCK_CMPXCHG, reg4(I386_EAX), reg4(I386_ECX), mem4(I386_EBX, 0));
	add1(block, I386_LOCK_CMPXCHG8B, cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 8, 8));
	expect_text("atomic", &fx, expected);
	fixture_close(&fx);
}

/* Checks emit atomic sizes: the exchanges and the compare-and-exchange take their suffix from the register, and the locked operation on memory its operation from the third operand and its suffix from the memory. */
static void
test_emit_atomic_sizes(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\txchgb\t%dl, (%ebx)",
		"\txchgw\t%cx, 2(%ebx)",
		"\tlock xaddw\t%cx, 8(%esi)",
		"\tlock xaddb\t%dl, (%ebx)",
		"\tlock cmpxchgb\t%dl, (%ebx)",
		"\tlock cmpxchgw\t%cx, 4(%ebx)",
		"\tlock orl\t$0, (%esp)",
		"\tlock andb\t%dl, 2(%ebx)",
		"\tlock xorw\t%cx, 4(%ebx)",
		"\tlock andl\t%ecx, (%esi)",
		"\tlock xorb\t$-56, (%esi)",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* A byte register is dl, a half register cx. */
	add2(block, I386_XCHG, cg_opd_reg(I386_EDX, 1), cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 0, 1));
	add2(block, I386_XCHG, cg_opd_reg(I386_ECX, 2), cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 2, 2));
	add2(block, I386_LOCK_XADD, cg_opd_reg(I386_ECX, 2), cg_opd_mem(I386_ESI, CG_REG_NONE, 1, 8, 2));
	add2(block, I386_LOCK_XADD, cg_opd_reg(I386_EDX, 1), cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 0, 1));
	add3(block, I386_LOCK_CMPXCHG, cg_opd_reg(I386_EAX, 1), cg_opd_reg(I386_EDX, 1), cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 0, 1));
	add3(block, I386_LOCK_CMPXCHG, cg_opd_reg(I386_EAX, 2), cg_opd_reg(I386_ECX, 2), cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 4, 2));

	/* The fence is a locked OR of zero into the top of the stack; the other forms name the operation by the opcode of the ordinary instruction. */
	add3(block, I386_LOCK_ARITH, mem4(I386_ESP, 0), imm(0), imm(I386_OR));
	add3(block, I386_LOCK_ARITH, cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 2, 1), cg_opd_reg(I386_EDX, 1), imm(I386_AND));
	add3(block, I386_LOCK_ARITH, cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 4, 2), cg_opd_reg(I386_ECX, 2), imm(I386_XOR));
	add3(block, I386_LOCK_ARITH, mem4(I386_ESI, 0), reg4(I386_ECX), imm(I386_AND));
	add3(block, I386_LOCK_ARITH, cg_opd_mem(I386_ESI, CG_REG_NONE, 1, 0, 1), cg_opd_imm(-56, 1), imm(I386_XOR));
	expect_text("atomic sizes", &fx, expected);
	fixture_close(&fx);
}

/* Appends an 8-byte atomic access of a kind to a block: the kind, the slots of the addresses, the value and the result, which are 8 bytes apart below ebp (0 operands for those the kind has none of). */
static void
add_atomic8(
	struct cg_block *block,
	unsigned kind,
	int has_value,
	int has_result)
{
	struct cg_inst *inst;

	/* The operands are the kind, then the slots that the kind has. */
	inst = cg_append(block, I386_ATOMIC8, 2, NULL);
	inst->op[0] = imm(kind);
	inst->op[1] = mem4(I386_EBP, -8);
	if (has_value) {
		inst->op[inst->operand_count] = mem4(I386_EBP, -16);
		inst->operand_count++;
	}

	if (has_result) {
		inst->op[inst->operand_count] = mem4(I386_EBP, -24);
		inst->operand_count++;
	}
}

/* Checks atomic8 emit: the text each kind of 8-byte atomic access expands to, with the x87 and without, in position-independent code, and with the labels of two of them apart. */
static void
test_atomic8_emit(void)
{
	static const char *const load_expected[] = {
		".L@.0:",
		"\tmovl\t-8(%ebp), %esi",
		"\tfildll\t(%esi)",
		"\tfistpll\t-24(%ebp)",
		NULL
	};
	static const char *const load_soft_expected[] = {
		".L@.0:",
		"\tmovl\t-8(%ebp), %esi",
		"\txorl\t%eax, %eax",
		"\txorl\t%edx, %edx",
		"\tmovl\t%eax, %ebx",
		"\tmovl\t%edx, %ecx",
		"\tlock cmpxchg8b\t(%esi)",
		"\tmovl\t%eax, -24(%ebp)",
		"\tmovl\t%edx, -20(%ebp)",
		NULL
	};
	static const char *const store_expected[] = {
		".L@.0:",
		"\tmovl\t-8(%ebp), %esi",
		"\tfildll\t-16(%ebp)",
		"\tfistpll\t(%esi)",
		NULL
	};
	static const char *const exchange_expected[] = {
		".L@.0:",
		"\tmovl\t-8(%ebp), %esi",
		"\tmovl\t(%esi), %eax",
		"\tmovl\t4(%esi), %edx",
		".L@.a0:",
		"\tmovl\t%eax, %ebx",
		"\tmovl\t%edx, %ecx",
		"\tmovl\t-16(%ebp), %ebx",
		"\tmovl\t-12(%ebp), %ecx",
		"\tlock cmpxchg8b\t(%esi)",
		"\tjne\t.L@.a0",
		NULL
	};
	static const char *const operations_expected[] = {
		".L@.0:",
		"\tmovl\t-8(%ebp), %esi",
		"\tmovl\t(%esi), %eax",
		"\tmovl\t4(%esi), %edx",
		".L@.a0:",
		"\tmovl\t%eax, %ebx",
		"\tmovl\t%edx, %ecx",
		"\tmovl\t-16(%ebp), %ebx",
		"\tmovl\t-12(%ebp), %ecx",
		"\tlock cmpxchg8b\t(%esi)",
		"\tjne\t.L@.a0",
		"\tmovl\t%eax, -24(%ebp)",
		"\tmovl\t%edx, -20(%ebp)",
		"\tmovl\t-8(%ebp), %esi",
		"\tmovl\t(%esi), %eax",
		"\tmovl\t4(%esi), %edx",
		".L@.a1:",
		"\tmovl\t%eax, %ebx",
		"\tmovl\t%edx, %ecx",
		"\taddl\t-16(%ebp), %ebx",
		"\tadcl\t-12(%ebp), %ecx",
		"\tlock cmpxchg8b\t(%esi)",
		"\tjne\t.L@.a1",
		"\tmovl\t%eax, -24(%ebp)",
		"\tmovl\t%edx, -20(%ebp)",
		"\tmovl\t-8(%ebp), %esi",
		"\tmovl\t(%esi), %eax",
		"\tmovl\t4(%esi), %edx",
		".L@.a2:",
		"\tmovl\t%eax, %ebx",
		"\tmovl\t%edx, %ecx",
		"\tsubl\t-16(%ebp), %ebx",
		"\tsbbl\t-12(%ebp), %ecx",
		"\tlock cmpxchg8b\t(%esi)",
		"\tjne\t.L@.a2",
		"\tmovl\t%eax, -24(%ebp)",
		"\tmovl\t%edx, -20(%ebp)",
		"\tmovl\t-8(%ebp), %esi",
		"\tmovl\t(%esi), %eax",
		"\tmovl\t4(%esi), %edx",
		".L@.a3:",
		"\tmovl\t%eax, %ebx",
		"\tmovl\t%edx, %ecx",
		"\tandl\t-16(%ebp), %ebx",
		"\tandl\t-12(%ebp), %ecx",
		"\tlock cmpxchg8b\t(%esi)",
		"\tjne\t.L@.a3",
		"\tmovl\t%eax, -24(%ebp)",
		"\tmovl\t%edx, -20(%ebp)",
		"\tmovl\t-8(%ebp), %esi",
		"\tmovl\t(%esi), %eax",
		"\tmovl\t4(%esi), %edx",
		".L@.a4:",
		"\tmovl\t%eax, %ebx",
		"\tmovl\t%edx, %ecx",
		"\torl\t-16(%ebp), %ebx",
		"\torl\t-12(%ebp), %ecx",
		"\tlock cmpxchg8b\t(%esi)",
		"\tjne\t.L@.a4",
		"\tmovl\t%eax, -24(%ebp)",
		"\tmovl\t%edx, -20(%ebp)",
		"\tmovl\t-8(%ebp), %esi",
		"\tmovl\t(%esi), %eax",
		"\tmovl\t4(%esi), %edx",
		".L@.a5:",
		"\tmovl\t%eax, %ebx",
		"\tmovl\t%edx, %ecx",
		"\txorl\t-16(%ebp), %ebx",
		"\txorl\t-12(%ebp), %ecx",
		"\tlock cmpxchg8b\t(%esi)",
		"\tjne\t.L@.a5",
		"\tmovl\t%eax, -24(%ebp)",
		"\tmovl\t%edx, -20(%ebp)",
		NULL
	};
	static const char *const compare_expected[] = {
		".L@.0:",
		"\tmovl\t-8(%ebp), %esi",
		"\tmovl\t-4(%ebp), %ecx",
		"\tmovl\t(%ecx), %eax",
		"\tmovl\t4(%ecx), %edx",
		"\tmovl\t-16(%ebp), %ebx",
		"\tmovl\t-12(%ebp), %ecx",
		"\tlock cmpxchg8b\t(%esi)",
		"\tsete\t%bl",
		"\tje\t.L@.a0",
		"\tmovl\t-4(%ebp), %ecx",
		"\tmovl\t%eax, (%ecx)",
		"\tmovl\t%edx, 4(%ecx)",
		".L@.a0:",
		"\tmovzbl\t%bl, %ebx",
		"\tmovl\t%ebx, -24(%ebp)",
		NULL
	};
	static const char *const pic_expected[] = {
		".L@.0:",
		"\tpushl\t%ebx",
		"\tmovl\t-8(%ebp), %esi",
		"\tfildll\t(%esi)",
		"\tfistpll\t-24(%ebp)",
		"\tpopl\t%ebx",
		"\tpushl\t%ebx",
		"\tmovl\t-8(%ebp), %esi",
		"\tmovl\t-4(%ebp), %ecx",
		"\tmovl\t(%ecx), %eax",
		"\tmovl\t4(%ecx), %edx",
		"\tmovl\t-16(%ebp), %ebx",
		"\tmovl\t-12(%ebp), %ecx",
		"\tlock cmpxchg8b\t(%esi)",
		"\tsete\t%bl",
		"\tje\t.L@.a1",
		"\tmovl\t-4(%ebp), %ecx",
		"\tmovl\t%eax, (%ecx)",
		"\tmovl\t%edx, 4(%ecx)",
		".L@.a1:",
		"\tmovzbl\t%bl, %ebx",
		"\tmovl\t%ebx, -24(%ebp)",
		"\tpopl\t%ebx",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	unsigned kind;

	/* A load with the x87 reads the memory without writing it and leaves the value in the result slot. */
	fixture_open(&fx);
	fx.module.features &= ~ZC_FEAT_SOFT_FLOAT;
	block = cg_block_new(&fx.func);
	add_atomic8(block, 0, 0, 1);
	expect_text("8-byte load, x87", &fx, load_expected);
	fixture_close(&fx);

	/* Without the x87 it is a compare-and-exchange of a value with itself. */
	fixture_open(&fx);
	fx.module.features |= ZC_FEAT_SOFT_FLOAT;
	block = cg_block_new(&fx.func);
	add_atomic8(block, 0, 0, 1);
	expect_text("8-byte load, soft float", &fx, load_soft_expected);
	fixture_close(&fx);

	/* A store that is not ordered with later loads is one access of the x87. */
	fixture_open(&fx);
	fx.module.features &= ~ZC_FEAT_SOFT_FLOAT;
	block = cg_block_new(&fx.func);
	add_atomic8(block, 1, 1, 0);
	expect_text("8-byte store, x87", &fx, store_expected);
	fixture_close(&fx);

	/* Without the x87, and for an exchange that drops the old value, the access is the loop. */
	fixture_open(&fx);
	fx.module.features |= ZC_FEAT_SOFT_FLOAT;
	block = cg_block_new(&fx.func);
	add_atomic8(block, 1, 1, 0);
	expect_text("8-byte store, soft float", &fx, exchange_expected);
	fixture_close(&fx);
	fixture_open(&fx);
	fx.module.features &= ~ZC_FEAT_SOFT_FLOAT;
	block = cg_block_new(&fx.func);
	add_atomic8(block, 2, 1, 0);
	expect_text("8-byte exchange, no result", &fx, exchange_expected);
	fixture_close(&fx);

	/* The six operations that return the old value, and the label of each is its own. */
	fixture_open(&fx);
	fx.module.features &= ~ZC_FEAT_SOFT_FLOAT;
	block = cg_block_new(&fx.func);
	for (kind = 2;
	     kind < 8;
	     kind++)
		add_atomic8(block, kind, 1, 1);

	expect_text("8-byte read-modify-writes", &fx, operations_expected);
	fixture_close(&fx);

	/* The compare-and-exchange tries once, and a failure writes what it found to the expected object. */
	fixture_open(&fx);
	fx.module.features &= ~ZC_FEAT_SOFT_FLOAT;
	block = cg_block_new(&fx.func);
	add_atomic8(block, 8, 1, 1);
	expect_text("8-byte compare and exchange", &fx, compare_expected);
	fixture_close(&fx);

	/* Position-independent code saves the table's pointer, which the expansion uses, and restores it after each. */
	fixture_open(&fx);
	fx.module.features &= ~ZC_FEAT_SOFT_FLOAT;
	fx.module.pic = 1;
	block = cg_block_new(&fx.func);
	add_atomic8(block, 0, 0, 1);
	add_atomic8(block, 8, 1, 1);
	expect_text("8-byte access, position independent", &fx, pic_expected);
	fixture_close(&fx);
}

/* Checks the jump table: the jump through the table, the table of block addresses, and the way a second table is numbered. */
static void
test_emit_jump_table(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tcmpl\t$2, %eax",
		"\tjmp\t*.L@.j0(,%eax,4)",
		"\t.p2align\t2",
		".L@.j0:",
		"\t.long\t.L@.1",
		"\t.long\t.L@.2",
		"\t.long\t.L@.1",
		".L@.1:",
		"\tjmp\t*.L@.j3(,%esi,4)",
		"\t.p2align\t2",
		".L@.j3:",
		"\t.long\t.L@.2",
		".L@.2:",
		"\tret",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);

	/* The first table: an instruction before the jump, three entries, and the label of the table after the jump. */
	block = cg_block_new(&fx.func);
	add2(block, I386_CMP, reg4(I386_EAX), imm(2));
	add2(block, I386_JMP_TABLE, reg4(I386_EAX), imm(0));
	add1(block, I386_JT_TARGET, cg_opd_block(1));
	add1(block, I386_JT_TARGET, cg_opd_block(2));
	add1(block, I386_JT_TARGET, cg_opd_block(1));

	/* The second: its index is in esi, which the jump reads through the table as any other register; its number is written in the labels. */
	block = cg_block_new(&fx.func);
	add2(block, I386_JMP_TABLE, reg4(I386_ESI), imm(3));
	add1(block, I386_JT_TARGET, cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add1(block, I386_RET, imm(0));

	/* The table is data after the jump, so the decoder is not run over it. */
	expect_text_with("jump table", &fx, expected, 0);
	fixture_close(&fx);
}

/*
 * Checks position-independent code: the lines that put the global offset table's start in ebx, the distance of a symbol from
 * it (a symbol operand with ebx as its base), the slot of a symbol, the call through the PLT, and the jump table of
 * distances from the table.
 */
static void
test_emit_pic(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tcall\t.L@.g0",
		".L@.g0:",
		"\tpopl\t%ebx",
		"\taddl\t$_GLOBAL_OFFSET_TABLE_+1, %ebx",
		"\tleal\tsym_d@GOTOFF(%ebx), %eax",
		"\tmovl\tsym_d@GOTOFF+4(%ebx), %ecx",
		"\tmovl\t%ecx, sym_d@GOTOFF+8(%ebx)",
		"\tmovl\tsym_d@GOT(%ebx), %edx",
		"\tcall\tsym_g@PLT",
		"\tret",
		NULL
	};
	static const char *const table_expected[] = {
		".L@.0:",
		"\tmovl\t.L@.j0@GOTOFF(%ebx,%eax,4), %eax",
		"\taddl\t%ebx, %eax",
		"\tjmp\t*%eax",
		"\t.p2align\t2",
		".L@.j0:",
		"\t.long\t.L@.1@GOTOFF",
		"\t.long\t.L@.2@GOTOFF",
		".L@.1:",
		"\tret",
		".L@.2:",
		"\tret",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct cg_operand slot;
	struct cg_operand distance;
	uint32_t symbol;

	/* The table's pointer, the references to a symbol in the three ways, and the call. */
	fixture_open(&fx);
	fx.module.pic = 1;
	symbol = fx.data_symbol + 1;
	block = cg_block_new(&fx.func);
	cg_append(block, I386_GOT_BASE, 1, NULL)->op[0] = reg4(I386_EBX);
	distance = cg_opd_symmem(symbol, 0, CG_REF_PCREL, 4);
	distance.u.mem.base = I386_EBX;
	add2(block, I386_LEA, reg4(I386_EAX), distance);
	distance = cg_opd_symmem(symbol, 4, CG_REF_PCREL, 4);
	distance.u.mem.base = I386_EBX;
	add2(block, I386_MOV, reg4(I386_ECX), distance);
	distance = cg_opd_symmem(symbol, 8, CG_REF_PCREL, 4);
	distance.u.mem.base = I386_EBX;
	add2(block, I386_MOV, distance, reg4(I386_ECX));
	slot = cg_opd_symmem(symbol, 0, CG_REF_GOT, 4);
	slot.u.mem.base = I386_EBX;
	add2(block, I386_MOV, reg4(I386_EDX), slot);
	add2(block, I386_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), imm(0));
	add1(block, I386_RET, imm(0));
	expect_text("pic", &fx, expected);
	fixture_close(&fx);

	/* The jump table holds the blocks' distances from the table and the jump adds the table's start to the entry. */
	fixture_open(&fx);
	fx.module.pic = 1;
	block = cg_block_new(&fx.func);
	add2(block, I386_JMP_TABLE, reg4(I386_EAX), imm(0));
	add1(block, I386_JT_TARGET, cg_opd_block(1));
	add1(block, I386_JT_TARGET, cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add1(block, I386_RET, imm(0));
	block = cg_block_new(&fx.func);
	add1(block, I386_RET, imm(0));
	expect_text_with("pic jump table", &fx, table_expected, 0);
	fixture_close(&fx);
}

/* Checks the labels: every block has one, the entry block and an empty block too, in the order of the blocks. */
static void
test_emit_block_labels(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tjmp\t.L@.2",
		".L@.1:",
		".L@.2:",
		"\tjmp\t.L@.0",
		".L@.3:",
		"\tret",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf label;
	char expected_label[32];

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add1(block, I386_JMP, cg_opd_block(2));
	cg_block_new(&fx.func);
	block = cg_block_new(&fx.func);
	add1(block, I386_JMP, cg_opd_block(0));
	block = cg_block_new(&fx.func);
	add1(block, I386_RET, imm(0));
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

/* Reads the size of the frame from the text of a function: the immediate of the subtraction from esp that follows the move of esp to ebp; -1 when there is none. */
static long
frame_size_in_text(
	const char *text)
{
	const char *cursor;

	/* The prologue is the first three lines at most; the subtraction, when there is one, is the third. */
	cursor = strstr(text, "\tmovl\t%esp, %ebp\n\tsubl\t$");
	if (cursor == NULL)
		return -1;

	cursor += strlen("\tmovl\t%esp, %ebp\n\tsubl\t$");
	return strtol(cursor, NULL, 10);
}

/*
 * Compiles every function of an IR text through lowering, allocation, frame layout and emission, and checks the
 * text: it assembles, every instruction decodes, the prologue and the epilogue are where the layout puts them, and
 * the frame keeps esp aligned at a call.
 */
static void
check_compiled(
	const char *name,
	const char *const *lines,
	int has_call,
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
	zc_diag_init(&diag, "test_i386_emit", stderr);
	ir_module_init(&module, &zc_target_i386, &diag);
	module.features = zc_target_i386.default_features & ~ZC_FEAT_SOFT_FLOAT;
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
	status = cg_compile_with(&module, &i386_cg_target_ops, 0, &text, &diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&text, 0);
	if (status == 0) {
		/* The text assembles and every instruction of it decodes. */
		check_assembles(name, (const char *)text.data, decode);

		/* The function starts with the frame pointer chain and ends with the return. */
		CHECK(strstr((const char *)text.data, "\tpushl\t%ebp\n\tmovl\t%esp, %ebp\n") != NULL);
		CHECK(strstr((const char *)text.data, "\tpopl\t%ebp\n\tret") != NULL);

		/* A function that calls finds esp aligned: the frame is 8 above a multiple of 16. */
		if (has_call) {
			frame = frame_size_in_text((const char *)text.data);
			CHECK(frame > 0);
			CHECK_I64(frame % 16, 8);
		}

		/* A function of software floating point has no x87 instruction. */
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

/* Compiles whole functions: a leaf, a call, a function that spills, a stack allocation, a table switch and a struct result. */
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
		"declare func $g",
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = call.i32 $g(i32 v1)",
		"  v3 = add.i32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const call_required[] = {
		"\tcall\tg@PLT\n",
		"\tmovl\t%ebx, -4(%ebp)\n",
		"\tmovl\t-4(%ebp), %ebx\n",
		NULL
	};
	static const char *const spill_ir[] = {
		"declare func $g",
		"func $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6) -> i32 {",
		"b0:",
		"  v7 = call.i32 $g()",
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
		"\tmovl\t%esi, -",
		"\tmovl\t%edi, -",
		"\tmovl\t-",
		NULL
	};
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
	static const char *const struct_required[] = {
		"\tret\t$4\n",
		NULL
	};
	static const char *const pair_ir[] = {
		"declare func $g",
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = add.i64 v1, v2",
		"  v4 = call.i64 $g(i64 v3)",
		"  v5 = sub.i64 v4, v1",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const pair_required[] = {
		"\tadcl\t",
		"\tsbbl\t",
		NULL
	};

	static const char *const x87_arith_ir[] = {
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
	static const char *const x87_compare_ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.flt.f64 v1, v2",
		"  v4 = fcmp.feq.f64 v1, v2",
		"  v5 = or.i32 v3, v4",
		"  cbr v5, b1, b2",
		"b1:",
		"  ret v5",
		"b2:",
		"  v6 = fcmp.fne.f64 v2, v1",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const x87_convert_ir[] = {
		"func $f global (i32 v1, f64 v2, f32 v3) -> i32 {",
		"b0:",
		"  v4 = sitofp.f64.i32 v1",
		"  v5 = fadd.f64 v4, v2",
		"  v6 = fpext.f64.f32 v3",
		"  v7 = fadd.f64 v5, v6",
		"  v8 = fptosi.i32.f64 v7",
		"  ret v8",
		"}",
		NULL
	};
	static const char *const x87_arith_required[] = {
		"\tfaddl\t",
		"\tfsubl\t",
		"\tfmull\t",
		"\tfdivl\t",
		"\tfchs\n",
		"\tfstpl\t",
		NULL
	};
	static const char *const x87_compare_required[] = {
		"\tfucompp\n",
		"\tfnstsw\t%ax\n",
		"\tsahf\n",
		NULL
	};
	static const char *const x87_convert_required[] = {
		"\tfildl\t",
		"\tfnstcw\t",
		"\tfldcw\t",
		"\tflds\t",
		NULL
	};
	static const char *const soft_ir[] = {
		"func $f global (f64 v1, f32 v2) -> f64 {",
		"b0:",
		"  v3 = fneg.f64 v1",
		"  v4 = fneg.f32 v2",
		"  ret v3",
		"}",
		NULL
	};

	/*
	 * A leaf needs no frame beyond its slots, and a function that calls does.  The name of
	 * a function is the symbol's name; the call's target is a symbol this module does not
	 * define, so it goes through the table of procedures.
	 */
	check_compiled("leaf", leaf_ir, 0, 1, 0, NULL);
	check_compiled("call", call_ir, 1, 1, 0, NULL);
	check_compiled("spill", spill_ir, 1, 1, 0, spill_required);
	check_compiled("alloca", alloca_ir, 0, 1, 0, NULL);
	check_compiled("struct result", struct_ir, 0, 1, 0, struct_required);
	check_compiled("pair", pair_ir, 1, 1, 0, pair_required);

	/* The table switch writes data after its jump, so the decoder is not run over it. */
	check_compiled("switch", switch_ir, 0, 0, 0, switch_required);

	/* The call that keeps a value in ebx saves and restores it around the function. */
	check_compiled("call saves", call_ir, 1, 1, 0, call_required);

	/* Hardware floating point: arithmetic, comparisons, conversions and the moves between float and double. */
	check_compiled("x87 arithmetic", x87_arith_ir, 0, 1, 0, x87_arith_required);
	check_compiled("x87 compare", x87_compare_ir, 0, 1, 0, x87_compare_required);
	check_compiled("x87 convert", x87_convert_ir, 0, 1, 0, x87_convert_required);

	/* Software floating point writes no x87 instruction at all. */
	check_compiled("soft float", soft_ir, 0, 1, 1, NULL);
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
	test_emit_control();
	test_emit_symbols();
	test_emit_x87();
	test_emit_atomic();
	test_emit_atomic_sizes();
	test_atomic8_emit();
	test_emit_jump_table();
	test_emit_pic();
	test_emit_tls();
	test_emit_tls_general_dynamic();
	test_emit_block_labels();
	test_emit_compiled_functions();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_i386_emit");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
