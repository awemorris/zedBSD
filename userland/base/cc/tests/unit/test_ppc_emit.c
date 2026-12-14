/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the PowerPC assembly text.
 *
 * Each test builds a machine function by hand, writes it with
 * ppc_emit_body and compares the text with lines written by hand from the
 * syntax of the assembler: the destination first, "%r3" and "%f1" for
 * registers, "%cr1" for a condition register field, "disp(%rA)" for memory,
 * a tab between the mnemonic and its operands.  The function under test is
 * a symbol of its module, so its labels are ".L@.<block>".
 *
 * The text is also run through the assembler and the independent decoder: every
 * instruction line must decode to an instruction, and the decoder's text, which
 * is the canonical spelling, must assemble to the very same word.  The far
 * branches are checked by the assembler's own range check on a branch.  The
 * two expansions that compute (the value of a condition and the jump through a
 * table) are run on a small machine written from the instruction set manual
 * (the machine reads the words the assembler made), and the results are
 * compared with what the condition and the table mean.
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
#include "ppc/ppc.h"
#include "tests/ppcdec.h"

/* The longest text of one line, and the most words of code the tests read back. */
#define LINE_MAX_TEXT		256
#define CODE_WORDS_MAX		70000

/* The module, the symbols and the machine function one test writes. */
struct emit_fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	const struct zc_target *target;
	int is_64;
	uint32_t function_symbol;	/* the function itself, which numbers its labels */
	uint32_t call_symbol;		/* an undefined function to call */
	uint32_t data_symbol;		/* a data object to address */
};

/* The kinds of operand a table row describes. */
enum spec_kind {
	SPEC_NONE,
	SPEC_REG,		/* value: register, size */
	SPEC_IMM,		/* value */
	SPEC_MEM,		/* value: base register, extra: displacement, size: access size */
	SPEC_INDEXED,		/* value: base register, extra: index register, size: access size */
	SPEC_DATA,		/* the data symbol: value: reference kind, extra: addend */
	SPEC_CALL		/* the function symbol: value: reference kind, extra: addend */
};

/* One operand of a row of a table of instructions. */
struct spec {
	enum spec_kind kind;
	int64_t value;
	int64_t extra;
	unsigned size;
};

/* One instruction of a table and the text written for it by hand. */
struct text_case {
	uint32_t opcode;
	struct spec op[4];
	const char *text;
};

/* A small machine that runs the words the assembler made: enough of the instruction set for the two expansions. */
struct machine {
	uint64_t gpr[32];
	uint64_t lr;
	uint64_t ctr;
	uint32_t cr;
	uint32_t pc;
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

/* Starts a module of the 64-bit or the 32-bit target with the symbols the tests use and an empty machine function named "f". */
static void
fixture_open(
	struct emit_fixture *fx,
	int is_64)
{
	/* The module of the target and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	fx->is_64 = is_64;
	fx->target = &zc_target_ppc32;
	if (is_64)
		fx->target = &zc_target_ppc64;

	zc_diag_init(&fx->diag, "test_ppc_emit", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, fx->target, &fx->diag);

	/* The symbols, numbered in the order they are made. */
	fx->function_symbol = ir_symbol_get(&fx->module, "f", IR_SYM_FUNCTION);
	fx->call_symbol = ir_symbol_get(&fx->module, "sym_g", IR_SYM_FUNCTION);
	fx->data_symbol = ir_symbol_get(&fx->module, "sym_d", IR_SYM_OBJECT);
	CHECK(fx->function_symbol != IR_NONE);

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

/* Returns a register operand. */
static struct cg_operand
reg(
	cg_reg number,
	unsigned size)
{
	return cg_opd_reg(number, size);
}

/* Returns an immediate operand. */
static struct cg_operand
imm(
	int64_t value)
{
	return cg_opd_imm(value, 8);
}

/* Appends an instruction of up to four operands to a block; operands that are none are not counted. */
static struct cg_inst *
add(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third,
	struct cg_operand fourth)
{
	struct cg_inst *inst;
	unsigned count;

	/* The operands used are those up to the last one given. */
	count = 0;
	if (first.kind != CG_OPD_NONE)
		count = 1;

	if (second.kind != CG_OPD_NONE)
		count = 2;

	if (third.kind != CG_OPD_NONE)
		count = 3;

	if (fourth.kind != CG_OPD_NONE)
		count = 4;

	inst = cg_append(block, opcode, count, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
	inst->op[3] = fourth;

	/* Succeeded: the new instruction. */
	return inst;
}

/* Builds the operand a row of a table describes. */
static struct cg_operand
operand_of(
	const struct emit_fixture *fx,
	const struct spec *spec)
{
	struct cg_operand operand;

	/* Builds the operand by its kind. */
	operand = cg_opd_none();
	switch (spec->kind) {
	case SPEC_REG:
		operand = cg_opd_reg((cg_reg)spec->value, spec->size);
		break;

	case SPEC_IMM:
		operand = cg_opd_imm(spec->value, 8);
		break;

	case SPEC_MEM:
		operand = cg_opd_mem((cg_reg)spec->value, CG_REG_NONE, 1, spec->extra, spec->size);
		break;

	case SPEC_INDEXED:
		operand = cg_opd_mem((cg_reg)spec->value, (cg_reg)spec->extra, 1, 0, spec->size);
		break;

	case SPEC_DATA:
		operand = cg_opd_sym(fx->data_symbol + 1, spec->extra, (enum cg_sym_ref)spec->value);
		break;

	case SPEC_CALL:
		operand = cg_opd_sym(fx->call_symbol + 1, spec->extra, (enum cg_sym_ref)spec->value);
		break;

	default:
		break;
	}

	/* Succeeded: the operand. */
	return operand;
}

/*
 * Assembles text for a target and decodes the code section it makes,
 * instruction by instruction, with the decoder written from the manuals.
 *
 * Every instruction line of the text (a tab, then a name that does not start
 * with a dot) must decode to an instruction; the text the decoder writes must
 * assemble to the same word again.  A line that is exactly the decoder's text is
 * checked as such.  A directive line that is data (".long") skips its four
 * bytes.  The words are returned in words (at most limit), with their count.
 */
static unsigned
check_assembles(
	const char *name,
	const char *text,
	const struct zc_target *target,
	int decode,
	uint32_t *words,
	unsigned limit)
{
	struct zc_diag diag;
	struct zc_diag second_diag;
	struct zc_obj obj;
	struct zc_obj second;
	struct zc_buf source;
	struct zc_buf again;
	const struct zc_obj_section *section;
	const struct zc_obj_section *second_section;
	const unsigned char *bytes;
	char decoded[LINE_MAX_TEXT];
	char line[LINE_MAX_TEXT];
	const char *cursor;
	size_t length;
	size_t position;
	size_t size;
	uint32_t word;
	uint32_t other;
	unsigned line_count;
	unsigned count;
	uint32_t section_index;
	int status;
	int is_64;

	is_64 = (target == &zc_target_ppc64);

	/* Puts the text in a code section, after the label of the function that the opening lines of a function would have written. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "\t.text\n\t.globl f\nf:\n");
	zc_buf_puts(&source, text);

	/* Assembles it; the assembler must have said nothing. */
	zc_diag_init(&diag, "test_ppc_emit", stderr);
	zc_obj_init(&obj, target);
	status = as_assemble("emit.s", (const char *)source.data, source.length, target, &obj, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);
	if (status != 0) {
		printf("  in case %s: the text does not assemble\n", name);
		zc_obj_free(&obj);
		zc_buf_free(&source);
		return 0;
	}

	/* Finds the code. */
	section_index = zc_obj_find_section(&obj, ".text");
	CHECK(section_index != ZC_OBJ_NONE);
	if (section_index == ZC_OBJ_NONE) {
		zc_obj_free(&obj);
		zc_buf_free(&source);
		return 0;
	}

	section = zc_obj_section_at(&obj, section_index);
	bytes = (const unsigned char *)section->data.data;
	size = section->data.length;

	/* Hands the words back to a test that runs them. */
	count = 0;
	for (position = 0;
	     position + 4 <= size && count < limit;
	     position += 4) {
		words[count] = ((uint32_t)bytes[position] << 24) | ((uint32_t)bytes[position + 1] << 16) | ((uint32_t)bytes[position + 2] << 8) | (uint32_t)bytes[position + 3];
		count++;
	}

	if (!decode) {
		zc_obj_free(&obj);
		zc_buf_free(&source);
		return count;
	}

	/* Walks the lines of the text in step with the words of the code. */
	position = 0;
	line_count = 0;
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

		/* A label is no instruction; data takes four bytes; another directive takes none. */
		if (line[0] != '\t')
			continue;

		if (strncmp(line, "\t.long", 6) == 0) {
			position += 4;
			continue;
		}

		if (line[1] == '.')
			continue;

		line_count++;
		if (position + 4 > size) {
			CHECK(position + 4 <= size);
			printf("  in case %s, line %u (%s): no word for it\n", name, line_count, line + 1);
			break;
		}

		word = ((uint32_t)bytes[position] << 24) | ((uint32_t)bytes[position + 1] << 16) | ((uint32_t)bytes[position + 2] << 8) | (uint32_t)bytes[position + 3];
		position += 4;
		status = ppcdec_decode(word, is_64, decoded, sizeof(decoded));
		CHECK_I64(status, 0);
		if (status != 0) {
			printf("  in case %s, line %u (%s): not decoded\n", name, line_count, line + 1);
			break;
		}

		/* The decoder's text assembles to the same word, so the line meant that instruction. */
		zc_buf_init(&again);
		zc_buf_puts(&again, "\t.text\n\t");
		zc_buf_puts(&again, decoded);
		zc_buf_putc(&again, '\n');
		zc_diag_init(&second_diag, "test_ppc_emit", stderr);
		zc_obj_init(&second, target);
		status = as_assemble("again.s", (const char *)again.data, again.length, target, &second, &second_diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			second_section = zc_obj_section_at(&second, zc_obj_find_section(&second, ".text"));
			CHECK_U64(second_section->data.length, 4);
			other = ((uint32_t)((const unsigned char *)second_section->data.data)[0] << 24) | ((uint32_t)((const unsigned char *)second_section->data.data)[1] << 16) |
				((uint32_t)((const unsigned char *)second_section->data.data)[2] << 8) | (uint32_t)((const unsigned char *)second_section->data.data)[3];
			CHECK_U64(other, word);
			if (other != word)
				printf("  in case %s, line %u: %s decodes to %s\n", name, line_count, line + 1, decoded);
		}

		zc_obj_free(&second);
		zc_buf_free(&again);
	}

	/* Every word of the code belongs to a line. */
	CHECK_U64(position, size);
	zc_obj_free(&obj);
	zc_buf_free(&source);
	return count;
}

/*
 * Appends one line of expected text and a newline.
 *
 * The labels of the function are numbered by the symbol of the function, so the
 * lines write the number as an at sign (".L@.1") and this puts the number in its place.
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

/* Writes the function of a fixture and returns its text (ended with a NUL) in text, which the caller frees. */
static void
write_function(
	struct emit_fixture *fx,
	struct zc_buf *text)
{
	/* The text of the emitter, ended with a NUL so that it compares as a string. */
	zc_buf_init(text);
	ppc_emit_body(&fx->func, &fx->module, text);
	zc_buf_putc(text, 0);
}

/* Writes the function of a fixture, compares it with the lines (ended by NULL), and runs the text through the assembler and the decoder. */
static void
expect_text(
	const char *name,
	struct emit_fixture *fx,
	const char *const *lines)
{
	struct zc_buf actual;
	struct zc_buf expected;
	static uint32_t words[CODE_WORDS_MAX];
	size_t number;

	/* The text of the emitter and the text written by hand. */
	write_function(fx, &actual);
	zc_buf_init(&expected);
	for (number = 0;
	     lines[number] != NULL;
	     number++)
		put_expected_line(&expected, lines[number], fx->function_symbol);

	zc_buf_putc(&expected, 0);
	compare_text(name, (const char *)actual.data, (const char *)expected.data);

	/* The assembler and the decoder read the text the emitter wrote. */
	check_assembles(name, (const char *)actual.data, fx->target, 1, words, CODE_WORDS_MAX);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
}

/* Appends a table of instructions to block 0 of a fixture. */
static void
add_cases(
	struct emit_fixture *fx,
	const struct text_case *cases,
	unsigned count)
{
	struct cg_block *block;
	unsigned number;

	/* Block 0 holds the instructions in order. */
	block = cg_block_at(&fx->func, 0);
	for (number = 0;
	     number < count;
	     number++)
		add(block, cases[number].opcode, operand_of(fx, &cases[number].op[0]), operand_of(fx, &cases[number].op[1]), operand_of(fx, &cases[number].op[2]), operand_of(fx, &cases[number].op[3]));
}

/* Runs a table of instructions through a function of one block and compares the whole text with the expected lines the table's rows hold. */
static void
run_cases(
	const char *name,
	int is_64,
	const struct text_case *cases,
	unsigned count)
{
	struct emit_fixture fx;
	struct zc_buf expected;
	struct zc_buf actual;
	static uint32_t words[CODE_WORDS_MAX];
	unsigned number;

	/* The function: one block of the instructions. */
	fixture_open(&fx, is_64);
	cg_block_new(&fx.func);
	add_cases(&fx, cases, count);

	/* The text expected: the entry of a 64-bit function, the label and the lines of the rows. */
	zc_buf_init(&expected);
	if (is_64) {
		put_expected_line(&expected, "\taddis\t%r2, %r12, (.TOC.-f)@ha", fx.function_symbol);
		put_expected_line(&expected, "\taddi\t%r2, %r2, (.TOC.-f)@l", fx.function_symbol);
		put_expected_line(&expected, "\t.localentry\tf, .-f", fx.function_symbol);
	}

	put_expected_line(&expected, ".L@.0:", fx.function_symbol);
	for (number = 0;
	     number < count;
	     number++)
		put_expected_line(&expected, cases[number].text, fx.function_symbol);

	zc_buf_putc(&expected, 0);

	/* Compares, then assembles and decodes the text. */
	write_function(&fx, &actual);
	compare_text(name, (const char *)actual.data, (const char *)expected.data);
	check_assembles(name, (const char *)actual.data, fx.target, 1, words, CODE_WORDS_MAX);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
	fixture_close(&fx);
}

/* Checks the name of every register: the general ones, the floating ones, the condition register fields and the special ones. */
static void
test_register_names(void)
{
	char expected[16];
	unsigned number;

	/* The general registers r1 to r31 are their own numbers; r0 comes after the others in the numbering. */
	for (number = 1;
	     number <= 31;
	     number++) {
		sprintf(expected, "r%u", number);
		CHECK_STR(ppc_register_name(number, 8), expected);
		CHECK_STR(ppc_register_name(number, 4), expected);
	}

	CHECK_STR(ppc_register_name(PPC_R0, 8), "r0");

	/* The floating-point registers f0 to f31. */
	for (number = 0;
	     number <= 31;
	     number++) {
		sprintf(expected, "f%u", number);
		CHECK_STR(ppc_register_name(PPC_F0 + number, 8), expected);
	}

	/* The fields of the condition register. */
	for (number = 0;
	     number <= 7;
	     number++) {
		sprintf(expected, "cr%u", number);
		CHECK_STR(ppc_register_name(PPC_CR0 + number, 4), expected);
	}

	/* The link, count and exception registers. */
	CHECK_STR(ppc_register_name(PPC_LR, 8), "lr");
	CHECK_STR(ppc_register_name(PPC_CTR, 8), "ctr");
	CHECK_STR(ppc_register_name(PPC_XER, 8), "xer");
}

/* Checks that a 64-bit function begins with its two entries and a 32-bit function does not. */
static void
test_entries(void)
{
	static const char *const expected_64[] = {
		"\taddis\t%r2, %r12, (.TOC.-f)@ha",
		"\taddi\t%r2, %r2, (.TOC.-f)@l",
		"\t.localentry\tf, .-f",
		".L@.0:",
		"\tblr",
		NULL
	};
	static const char *const expected_32[] = {
		".L@.0:",
		"\tblr",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf text;
	struct zc_buf body;
	struct zc_diag diag;
	struct zc_obj obj;
	const struct zc_obj_symbol *function;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *first;
	const struct zc_obj_reloc *second;
	uint32_t number;
	uint32_t symbol_count;
	int found;

	/* The 64-bit function: the two entries, the label, the return (whose mask is not in the text). */
	fixture_open(&fx, 1);
	block = cg_block_new(&fx.func);
	add(block, PPC_BLR, imm(3), cg_opd_none(), cg_opd_none(), cg_opd_none());
	expect_text("entries 64", &fx, expected_64);
	fixture_close(&fx);

	/* The 32-bit function has no global entry. */
	fixture_open(&fx, 0);
	block = cg_block_new(&fx.func);
	add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
	expect_text("entries 32", &fx, expected_32);
	fixture_close(&fx);

	/* The assembler turns the entry into relocations of the TOC against the function, and records the local entry offset 8 in the symbol. */
	fixture_open(&fx, 1);
	block = cg_block_new(&fx.func);
	add(block, PPC_BLR, imm(3), cg_opd_none(), cg_opd_none(), cg_opd_none());
	write_function(&fx, &body);
	zc_buf_init(&text);
	zc_buf_puts(&text, "\t.text\n\t.globl f\nf:\n");
	zc_buf_puts(&text, (const char *)body.data);
	zc_diag_init(&diag, "test_ppc_emit", stderr);
	zc_obj_init(&obj, &zc_target_ppc64);
	CHECK_I64(as_assemble("entry.s", (const char *)text.data, text.length, &zc_target_ppc64, &obj, &diag), 0);
	section = zc_obj_section_at(&obj, zc_obj_find_section(&obj, ".text"));
	CHECK_U64(section->relocs.count, 2);
	if (section->relocs.count == 2) {
		first = zc_vec_at(&section->relocs, 0);
		second = zc_vec_at(&section->relocs, 1);
		CHECK_U64(first->type, ZC_R_PPC64_REL16_HA);
		CHECK_U64(second->type, ZC_R_PPC64_REL16_LO);
		CHECK_U64(first->offset, 2);
		CHECK_U64(second->offset, 6);
		CHECK_STR(zc_obj_symbol_at(&obj, first->symbol)->name, ".TOC.");
	}

	/* The symbol of the function carries the offset 8, which the other field holds as the code 3 in its upper three bits. */
	found = 0;
	symbol_count = (uint32_t)obj.symbols.count;
	for (number = 1;
	     number < symbol_count;
	     number++) {
		function = zc_obj_symbol_at(&obj, number);
		if (strcmp(function->name, "f") == 0) {
			found = 1;
			CHECK_U64(function->other >> 5, 3);
		}
	}

	CHECK(found);
	zc_obj_free(&obj);
	zc_buf_free(&text);
	zc_buf_free(&body);
	fixture_close(&fx);
}

/* Checks the integer instructions of three registers and two, in the word and the doubleword form. */
static void
test_integer_registers(void)
{
	static const struct text_case cases[] = {
		{ PPC_ADD, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tadd\t%r3, %r4, %r5" },
		{ PPC_ADD, { { SPEC_REG, PPC_R14, 0, 4 }, { SPEC_REG, PPC_R15, 0, 4 }, { SPEC_REG, PPC_R31, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tadd\t%r14, %r15, %r31" },
		{ PPC_ADDC, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\taddc\t%r3, %r4, %r5" },
		{ PPC_ADDE, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tadde\t%r3, %r4, %r5" },
		{ PPC_ADDZE, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddze\t%r3, %r4" },
		{ PPC_SUBF, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tsubf\t%r3, %r4, %r5" },
		{ PPC_SUBFC, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tsubfc\t%r3, %r4, %r5" },
		{ PPC_SUBFE, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tsubfe\t%r3, %r4, %r5" },
		{ PPC_SUBFZE, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tsubfze\t%r3, %r4" },
		{ PPC_NEG, { { SPEC_REG, PPC_R6, 0, 8 }, { SPEC_REG, PPC_R7, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tneg\t%r6, %r7" },
		{ PPC_MULL, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tmullw\t%r3, %r4, %r5" },
		{ PPC_MULHWU, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tmulhwu\t%r3, %r4, %r5" },
		{ PPC_DIVS, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tdivw\t%r3, %r4, %r5" },
		{ PPC_DIVU, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tdivwu\t%r3, %r4, %r5" },
		{ PPC_AND, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tand\t%r3, %r4, %r5" },
		{ PPC_ANDC, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tandc\t%r3, %r4, %r5" },
		{ PPC_OR, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tor\t%r3, %r4, %r5" },
		{ PPC_XOR, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\txor\t%r3, %r4, %r5" },
		{ PPC_NOR, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tnor\t%r3, %r4, %r5" },
		{ PPC_SL, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tslw\t%r3, %r4, %r5" },
		{ PPC_SR, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tsrw\t%r3, %r4, %r5" },
		{ PPC_SRA, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tsraw\t%r3, %r4, %r5" },
		{ PPC_EXTSB, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\textsb\t%r3, %r4" },
		{ PPC_EXTSH, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\textsh\t%r3, %r4" },
		{ PPC_MR, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tmr\t%r3, %r4" },
		{ PPC_MR, { { SPEC_REG, PPC_R0, 0, 8 }, { SPEC_REG, PPC_R12, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tmr\t%r0, %r12" },
		{ PPC_MULL, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tmulld\t%r3, %r4, %r5" },
		{ PPC_DIVS, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tdivd\t%r3, %r4, %r5" },
		{ PPC_DIVU, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tdivdu\t%r3, %r4, %r5" },
		{ PPC_SL, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tsld\t%r3, %r4, %r5" },
		{ PPC_SR, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tsrd\t%r3, %r4, %r5" },
		{ PPC_SRA, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tsrad\t%r3, %r4, %r5" },
		{ PPC_EXTSW, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\textsw\t%r3, %r4" }
	};

	/* Every instruction of the table is in the word form unless its first operand is eight bytes; the doubleword forms after the 26th are 64-bit only. */
	run_cases("integer registers 64", 1, cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
	run_cases("integer registers 32", 0, cases, 26);
}

/* Checks the instructions with an immediate: the sixteen-bit forms, the shifts by a constant and the rotates. */
static void
test_integer_immediates(void)
{
	static const struct text_case cases[] = {
		{ PPC_LI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_IMM, -5, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tli\t%r3, -5" },
		{ PPC_LI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_IMM, 32767, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tli\t%r3, 32767" },
		{ PPC_LIS, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_IMM, -32768, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlis\t%r3, -32768" },
		{ PPC_LIS, { { SPEC_REG, PPC_R11, 0, 4 }, { SPEC_IMM, 4660, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlis\t%r11, 4660" },
		{ PPC_ADDI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, -32768, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddi\t%r3, %r4, -32768" },
		{ PPC_ADDI, { { SPEC_REG, PPC_R1, 0, 8 }, { SPEC_REG, PPC_R1, 0, 8 }, { SPEC_IMM, 128, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddi\t%r1, %r1, 128" },
		{ PPC_ADDIS, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 32767, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddis\t%r3, %r4, 32767" },
		{ PPC_SUBFIC, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 7, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tsubfic\t%r3, %r4, 7" },
		{ PPC_MULLI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, -3, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tmulli\t%r3, %r4, -3" },
		{ PPC_ORI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 65535, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tori\t%r3, %r4, 65535" },
		{ PPC_ORIS, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 4096, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\toris\t%r3, %r4, 4096" },
		{ PPC_XORI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 1, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\txori\t%r3, %r4, 1" },
		{ PPC_XORIS, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 255, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\txoris\t%r3, %r4, 255" },
		{ PPC_ANDI_DOT, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 255, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tandi.\t%r3, %r4, 255" },
		{ PPC_SRAI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 5, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tsrawi\t%r3, %r4, 5" },
		{ PPC_RLWINM, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 5, 0, 0 }, { SPEC_IMM, 796, 0, 0 } }, "\trlwinm\t%r3, %r4, 5, 3, 28" },
		{ PPC_RLWINM, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_IMM, 31, 0, 0 }, { SPEC_IMM, 8095, 0, 0 } }, "\trlwinm\t%r3, %r3, 31, 31, 31" },
		{ PPC_RLWINM, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 0, 0, 0 }, { SPEC_IMM, 6175, 0, 0 } }, "\trlwinm\t%r3, %r4, 0, 24, 31" },
		{ PPC_RLWIMI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_IMM, 16, 0, 0 }, { SPEC_IMM, 15, 0, 0 } }, "\trlwimi\t%r3, %r4, 16, 0, 15" },
		{ PPC_SRAI, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_IMM, 40, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tsradi\t%r3, %r4, 40" },
		{ PPC_RLDICL, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_IMM, 0, 0, 0 }, { SPEC_IMM, 32, 0, 0 } }, "\trldicl\t%r3, %r4, 0, 32" },
		{ PPC_RLDICR, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_IMM, 32, 0, 0 }, { SPEC_IMM, 31, 0, 0 } }, "\trldicr\t%r3, %r4, 32, 31" },
		{ PPC_RLDICR, { { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_IMM, 0, 0, 0 }, { SPEC_IMM, 59, 0, 0 } }, "\trldicr\t%r5, %r5, 0, 59" }
	};

	/* The immediates are written as they are held: signed for the signed forms, as the unsigned number for the others. */
	run_cases("integer immediates 64", 1, cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
	run_cases("integer immediates 32", 0, cases, 19);
}

/* Checks the compares: the word and the doubleword form, with registers and with an immediate. */
static void
test_compares(void)
{
	static const struct text_case cases[] = {
		{ PPC_CMP, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcmpw\t%r3, %r4" },
		{ PPC_CMPL, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcmplw\t%r3, %r4" },
		{ PPC_CMPI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_IMM, -1, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcmpwi\t%r3, -1" },
		{ PPC_CMPLI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_IMM, 65535, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcmplwi\t%r3, 65535" },
		{ PPC_CMP, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcmpd\t%r3, %r4" },
		{ PPC_CMPL, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcmpld\t%r3, %r4" },
		{ PPC_CMPI, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_IMM, -32768, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcmpdi\t%r3, -32768" },
		{ PPC_CMPLI, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_IMM, 4, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcmpldi\t%r3, 4" }
	};

	/* A compare names no condition register field: it writes cr0. */
	run_cases("compares 64", 1, cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
	run_cases("compares 32", 0, cases, 4);
}

/* Checks every load and store: the size of the access chooses the mnemonic, a store writes the register first. */
static void
test_memory(void)
{
	static const struct text_case cases[] = {
		{ PPC_LOAD, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_MEM, PPC_R4, 8, 1 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlbz\t%r3, 8(%r4)" },
		{ PPC_LOAD, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_MEM, PPC_R4, -2, 2 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlhz\t%r3, -2(%r4)" },
		{ PPC_LOAD, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_MEM, PPC_R4, 32764, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlwz\t%r3, 32764(%r4)" },
		{ PPC_LOAD, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_MEM, PPC_R1, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlwz\t%r3, 0(%r1)" },
		{ PPC_STORE, { { SPEC_MEM, PPC_R4, 8, 1 }, { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstb\t%r3, 8(%r4)" },
		{ PPC_STORE, { { SPEC_MEM, PPC_R4, -32768, 2 }, { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tsth\t%r3, -32768(%r4)" },
		{ PPC_STORE, { { SPEC_MEM, PPC_R4, 4, 4 }, { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstw\t%r3, 4(%r4)" },
		{ PPC_STU, { { SPEC_MEM, PPC_R1, -32, 4 }, { SPEC_REG, PPC_R1, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstwu\t%r1, -32(%r1)" },
		{ PPC_LOADX, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_INDEXED, PPC_R4, PPC_R5, 1 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlbzx\t%r3, %r4, %r5" },
		{ PPC_LOADX, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_INDEXED, PPC_R4, PPC_R5, 2 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlhzx\t%r3, %r4, %r5" },
		{ PPC_LOADX, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_INDEXED, PPC_R12, PPC_R0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlwzx\t%r3, %r12, %r0" },
		{ PPC_STOREX, { { SPEC_INDEXED, PPC_R4, PPC_R5, 1 }, { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstbx\t%r3, %r4, %r5" },
		{ PPC_STOREX, { { SPEC_INDEXED, PPC_R4, PPC_R5, 2 }, { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tsthx\t%r3, %r4, %r5" },
		{ PPC_STOREX, { { SPEC_INDEXED, PPC_R4, PPC_R5, 4 }, { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstwx\t%r3, %r4, %r5" },
		{ PPC_LFS, { { SPEC_REG, PPC_F1, 0, 4 }, { SPEC_MEM, PPC_R3, 4, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlfs\t%f1, 4(%r3)" },
		{ PPC_LFD, { { SPEC_REG, PPC_F31, 0, 8 }, { SPEC_MEM, PPC_R1, 104, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlfd\t%f31, 104(%r1)" },
		{ PPC_STFS, { { SPEC_MEM, PPC_R3, -4, 4 }, { SPEC_REG, PPC_F2, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstfs\t%f2, -4(%r3)" },
		{ PPC_STFD, { { SPEC_MEM, PPC_R1, 96, 8 }, { SPEC_REG, PPC_F14, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstfd\t%f14, 96(%r1)" },
		{ PPC_LOAD, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_MEM, PPC_R4, -8, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tld\t%r3, -8(%r4)" },
		{ PPC_STORE, { { SPEC_MEM, PPC_R4, 16, 8 }, { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstd\t%r3, 16(%r4)" },
		{ PPC_STU, { { SPEC_MEM, PPC_R1, -128, 8 }, { SPEC_REG, PPC_R1, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstdu\t%r1, -128(%r1)" },
		{ PPC_LOADX, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_INDEXED, PPC_R4, PPC_R5, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tldx\t%r3, %r4, %r5" },
		{ PPC_STOREX, { { SPEC_INDEXED, PPC_R4, PPC_R5, 8 }, { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstdx\t%r3, %r4, %r5" }
	};

	/* The first eighteen are available on both CPUs; the doubleword forms follow. */
	run_cases("memory 64", 1, cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
	run_cases("memory 32", 0, cases, 18);
}

/* Checks the floating-point instructions: a single is the form with an s, the two operands of a compare follow cr1. */
static void
test_floating(void)
{
	static const struct text_case cases[] = {
		{ PPC_FADD, { { SPEC_REG, PPC_F1, 0, 8 }, { SPEC_REG, PPC_F2, 0, 8 }, { SPEC_REG, PPC_F3, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tfadd\t%f1, %f2, %f3" },
		{ PPC_FADD, { { SPEC_REG, PPC_F1, 0, 4 }, { SPEC_REG, PPC_F2, 0, 4 }, { SPEC_REG, PPC_F3, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tfadds\t%f1, %f2, %f3" },
		{ PPC_FSUB, { { SPEC_REG, PPC_F4, 0, 8 }, { SPEC_REG, PPC_F5, 0, 8 }, { SPEC_REG, PPC_F6, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tfsub\t%f4, %f5, %f6" },
		{ PPC_FSUB, { { SPEC_REG, PPC_F4, 0, 4 }, { SPEC_REG, PPC_F5, 0, 4 }, { SPEC_REG, PPC_F6, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tfsubs\t%f4, %f5, %f6" },
		{ PPC_FMUL, { { SPEC_REG, PPC_F7, 0, 8 }, { SPEC_REG, PPC_F8, 0, 8 }, { SPEC_REG, PPC_F9, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tfmul\t%f7, %f8, %f9" },
		{ PPC_FMUL, { { SPEC_REG, PPC_F7, 0, 4 }, { SPEC_REG, PPC_F8, 0, 4 }, { SPEC_REG, PPC_F9, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tfmuls\t%f7, %f8, %f9" },
		{ PPC_FDIV, { { SPEC_REG, PPC_F10, 0, 8 }, { SPEC_REG, PPC_F11, 0, 8 }, { SPEC_REG, PPC_F12, 0, 8 }, { SPEC_NONE, 0, 0, 0 } }, "\tfdiv\t%f10, %f11, %f12" },
		{ PPC_FDIV, { { SPEC_REG, PPC_F10, 0, 4 }, { SPEC_REG, PPC_F11, 0, 4 }, { SPEC_REG, PPC_F12, 0, 4 }, { SPEC_NONE, 0, 0, 0 } }, "\tfdivs\t%f10, %f11, %f12" },
		{ PPC_FNEG, { { SPEC_REG, PPC_F1, 0, 8 }, { SPEC_REG, PPC_F2, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tfneg\t%f1, %f2" },
		{ PPC_FABS, { { SPEC_REG, PPC_F1, 0, 8 }, { SPEC_REG, PPC_F2, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tfabs\t%f1, %f2" },
		{ PPC_FMR, { { SPEC_REG, PPC_F1, 0, 8 }, { SPEC_REG, PPC_F30, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tfmr\t%f1, %f30" },
		{ PPC_FRSP, { { SPEC_REG, PPC_F1, 0, 4 }, { SPEC_REG, PPC_F2, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tfrsp\t%f1, %f2" },
		{ PPC_FCTIWZ, { { SPEC_REG, PPC_F1, 0, 8 }, { SPEC_REG, PPC_F2, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tfctiwz\t%f1, %f2" },
		{ PPC_FCMPU, { { SPEC_REG, PPC_F1, 0, 8 }, { SPEC_REG, PPC_F2, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tfcmpu\t%cr1, %f1, %f2" },
		{ PPC_CROR, { { SPEC_IMM, 6, 0, 0 }, { SPEC_IMM, 4, 0, 0 }, { SPEC_IMM, 6, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcror\t6, 4, 6" },
		{ PPC_FCTIDZ, { { SPEC_REG, PPC_F1, 0, 8 }, { SPEC_REG, PPC_F2, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tfctidz\t%f1, %f2" },
		{ PPC_FCFID, { { SPEC_REG, PPC_F1, 0, 8 }, { SPEC_REG, PPC_F2, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tfcfid\t%f1, %f2" }
	};

	/* The last two, the conversions of a doubleword, are only on the 64-bit CPU. */
	run_cases("floating 64", 1, cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
	run_cases("floating 32", 0, cases, 15);
}

/* Checks the instructions of calls and linkage and the ones that have no operand text. */
static void
test_linkage(void)
{
	static const struct text_case cases[] = {
		{ PPC_MFLR, { { SPEC_REG, PPC_R0, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tmflr\t%r0" },
		{ PPC_MTLR, { { SPEC_REG, PPC_R0, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tmtlr\t%r0" },
		{ PPC_MTCTR, { { SPEC_REG, PPC_R12, 0, 8 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tmtctr\t%r12" },
		{ PPC_BL, { { SPEC_CALL, CG_REF_CALL, 0, 0 }, { SPEC_IMM, 33026, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tbl\tsym_g" },
		{ PPC_BL, { { SPEC_CALL, CG_REF_CALL, 16, 0 }, { SPEC_IMM, 3, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tbl\tsym_g+16" },
		{ PPC_NOP_AFTER_CALL, { { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tnop" },
		{ PPC_BCTRL, { { SPEC_IMM, 258, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tbctrl" },
		{ PPC_CR6_SET, { { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcreqv\t6, 6, 6" },
		{ PPC_CR6_CLEAR, { { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tcrxor\t6, 6, 6" },
		{ PPC_ALLOCA_ADDR, { { SPEC_REG, PPC_R15, 0, 8 }, { SPEC_IMM, 96, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddi\t%r15, %r1, 96" },
		{ PPC_SYNC, { { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tsync" },
		{ PPC_ISYNC, { { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tisync" },
		{ PPC_BCTR, { { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tbctr" },
		{ PPC_BLR, { { SPEC_IMM, 1023, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tblr" },
		{ PPC_TOC_RESTORE, { { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tld\t%r2, 24(%r1)" },
		{ PPC_LWSYNC, { { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlwsync" }
	};

	/* The packed operands and the masks that only the allocator reads are not in the text; the restore of the TOC pointer and lwsync are 64-bit only. */
	run_cases("linkage 64", 1, cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
	run_cases("linkage 32", 0, cases, 14);
}

/* Checks the symbols: the halves of an address with the modifier of how it is reached, by CPU. */
static void
test_symbols(void)
{
	static const struct text_case cases_64[] = {
		{ PPC_ADDIS, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R2, 0, 8 }, { SPEC_DATA, CG_REF_PCREL, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddis\t%r3, %r2, sym_d@toc@ha" },
		{ PPC_ADDI, { { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_REG, PPC_R3, 0, 8 }, { SPEC_DATA, CG_REF_PCREL, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddi\t%r3, %r3, sym_d@toc@l" },
		{ PPC_ADDIS, { { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_REG, PPC_R2, 0, 8 }, { SPEC_DATA, CG_REF_PCREL, 8, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddis\t%r4, %r2, sym_d+8@toc@ha" },
		{ PPC_ADDI, { { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_REG, PPC_R4, 0, 8 }, { SPEC_DATA, CG_REF_PCREL, 8, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddi\t%r4, %r4, sym_d+8@toc@l" },
		{ PPC_ADDIS, { { SPEC_REG, PPC_R5, 0, 8 }, { SPEC_REG, PPC_R2, 0, 8 }, { SPEC_DATA, CG_REF_PCREL, -24, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddis\t%r5, %r2, sym_d-24@toc@ha" },
		{ PPC_ADDIS, { { SPEC_REG, PPC_R6, 0, 8 }, { SPEC_REG, PPC_R2, 0, 8 }, { SPEC_DATA, CG_REF_GOT, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddis\t%r6, %r2, sym_d@got@ha" },
		{ PPC_ADDI, { { SPEC_REG, PPC_R6, 0, 8 }, { SPEC_REG, PPC_R6, 0, 8 }, { SPEC_DATA, CG_REF_GOT, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddi\t%r6, %r6, sym_d@got@l" }
	};
	static const struct text_case cases_32[] = {
		{ PPC_ADDIS, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R0, 0, 4 }, { SPEC_DATA, CG_REF_PCREL, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddis\t%r3, %r0, sym_d@ha" },
		{ PPC_ADDI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_DATA, CG_REF_PCREL, 4, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddi\t%r3, %r3, sym_d+4@l" },

		/* The address of a global: lis takes the high half of the symbol (@ha), addi the low half (@l); a load and a store go through the address. */
		{ PPC_LIS, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_DATA, CG_REF_PCREL, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlis\t%r3, sym_d@ha" },
		{ PPC_ADDI, { { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_REG, PPC_R3, 0, 4 }, { SPEC_DATA, CG_REF_PCREL, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddi\t%r3, %r3, sym_d@l" },
		{ PPC_LOAD, { { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_MEM, PPC_R3, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlwz\t%r4, 0(%r3)" },
		{ PPC_LIS, { { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_DATA, CG_REF_PCREL, 8, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlis\t%r5, sym_d+8@ha" },
		{ PPC_ADDI, { { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_REG, PPC_R5, 0, 4 }, { SPEC_DATA, CG_REF_PCREL, 8, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddi\t%r5, %r5, sym_d+8@l" },
		{ PPC_STORE, { { SPEC_MEM, PPC_R5, 0, 4 }, { SPEC_REG, PPC_R4, 0, 4 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tstw\t%r4, 0(%r5)" },
		{ PPC_LIS, { { SPEC_REG, PPC_R6, 0, 4 }, { SPEC_DATA, CG_REF_PCREL, -4, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlis\t%r6, sym_d-4@ha" },

		/* The address of a function (a function pointer constant) is made the same way. */
		{ PPC_LIS, { { SPEC_REG, PPC_R7, 0, 4 }, { SPEC_CALL, CG_REF_PCREL, 0, 0 }, { SPEC_NONE, 0, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\tlis\t%r7, sym_g@ha" },
		{ PPC_ADDI, { { SPEC_REG, PPC_R7, 0, 4 }, { SPEC_REG, PPC_R7, 0, 4 }, { SPEC_CALL, CG_REF_PCREL, 0, 0 }, { SPEC_NONE, 0, 0, 0 } }, "\taddi\t%r7, %r7, sym_g@l" }
	};

	/* On the 64-bit CPU a symbol is relative to r2 (or its GOT slot); on the 32-bit one the halves are absolute. */
	run_cases("symbols 64", 1, cases_64, (unsigned)(sizeof(cases_64) / sizeof(cases_64[0])));
	run_cases("symbols 32", 0, cases_32, (unsigned)(sizeof(cases_32) / sizeof(cases_32[0])));
}

/* Checks the labels and the branches: a jump to the next block is left out, the names of the conditions, and the register field of a condition. */
static void
test_branches(void)
{
	static const char *const expected[] = {
		".L@.0:",
		"\tcmpw\t%r3, %r4",
		"\tblt\t.L@.2",
		"\tbge\t.L@.2",
		"\tbgt\t.L@.2",
		"\tble\t.L@.2",
		"\tbeq\t.L@.2",
		"\tbne\t.L@.2",
		"\tbun\t.L@.2",
		"\tbnu\t.L@.2",
		"\tblt\t%cr1, .L@.2",
		"\tbge\t%cr1, .L@.2",
		"\tbgt\t%cr1, .L@.2",
		"\tble\t%cr1, .L@.2",
		"\tbeq\t%cr1, .L@.2",
		"\tbne\t%cr1, .L@.2",
		"\tbun\t%cr1, .L@.2",
		"\tbnu\t%cr1, .L@.2",
		"\tbeq\t%cr7, .L@.2",
		"\tb\t.L@.3",
		".L@.1:",
		"\tli\t%r3, 1",
		"\tb\t.L@.3",
		".L@.2:",
		"\tli\t%r3, 2",
		".L@.3:",
		"\tblr",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	unsigned condition;
	unsigned field;

	/* Block 0 compares and branches on every condition of cr0 and cr1; the jump to block 1 is not to the next block of the last branch since it goes to 3. */
	fixture_open(&fx, 0);
	block = cg_block_new(&fx.func);
	cg_block_new(&fx.func);
	cg_block_new(&fx.func);
	cg_block_new(&fx.func);
	add(block, PPC_CMP, reg(PPC_R3, 4), reg(PPC_R4, 4), cg_opd_none(), cg_opd_none());
	for (field = 0;
	     field < 2;
	     field++) {
		for (condition = 0;
		     condition < 8;
		     condition++)
			add(block, PPC_BC, imm(field), imm(condition), cg_opd_block(2), cg_opd_none());
	}

	add(block, PPC_BC, imm(7), imm(PPC_CC_EQ), cg_opd_block(2), cg_opd_none());
	add(block, PPC_B, cg_opd_block(3), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_at(&fx.func, 1);
	add(block, PPC_LI, reg(PPC_R3, 4), imm(1), cg_opd_none(), cg_opd_none());
	add(block, PPC_B, cg_opd_block(3), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_at(&fx.func, 2);
	add(block, PPC_LI, reg(PPC_R3, 4), imm(2), cg_opd_none(), cg_opd_none());

	/* Block 2 falls into block 3: its last jump is to the next block and is not written. */
	add(block, PPC_B, cg_opd_block(3), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_at(&fx.func, 3);
	add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
	expect_text("branches", &fx, expected);
	fixture_close(&fx);
}

/*
 * The value of a bit of the condition register field for a condition, written from the meaning of the
 * condition: the bits of a field are less than, greater than, equal and unordered.
 */
static int
condition_holds(
	unsigned condition,
	unsigned nibble)
{
	int less;
	int greater;
	int equal;
	int unordered;

	/* The four bits of the field, most significant first. */
	less = (nibble & 8U) != 0;
	greater = (nibble & 4U) != 0;
	equal = (nibble & 2U) != 0;
	unordered = (nibble & 1U) != 0;

	/* The condition is true when its bit is set (or clear for the negative conditions). */
	if (condition == PPC_CC_LT)
		return less;

	if (condition == PPC_CC_GE)
		return !less;

	if (condition == PPC_CC_GT)
		return greater;

	if (condition == PPC_CC_LE)
		return !greater;

	if (condition == PPC_CC_EQ)
		return equal;

	if (condition == PPC_CC_NE)
		return !equal;

	if (condition == PPC_CC_UN)
		return unordered;

	/* The last: not unordered. */
	return !unordered;
}

/* Returns the signed value of the low 16 bits of a word. */
static int64_t
low_signed(
	uint32_t word)
{
	int64_t value;

	/* The field is a two's complement number of 16 bits. */
	value = (int64_t)(word & 0xFFFFU);
	if (value >= 32768)
		value -= 65536;

	/* Succeeded: the signed value. */
	return value;
}

/*
 * Runs one instruction of the small machine, from the manuals: the ones the table jump and the condition value use.
 *
 * Returns 0 after an instruction, 1 after a branch through the count register (pc is the target), or -1 for a word it does not know.
 */
static int
machine_step(
	struct machine *m,
	const unsigned char *code,
	size_t size)
{
	uint32_t word;
	uint32_t primary;
	uint32_t extended;
	uint32_t rt;
	uint32_t ra;
	uint32_t rb;
	uint32_t shift;
	uint32_t begin;
	uint32_t end;
	uint32_t rotated;
	uint32_t mask;
	uint32_t special;
	uint64_t address;
	int64_t displacement;

	/* Fetches the word at the program counter. */
	if ((size_t)m->pc + 4 > size)
		return -1;

	word = ((uint32_t)code[m->pc] << 24) | ((uint32_t)code[m->pc + 1] << 16) | ((uint32_t)code[m->pc + 2] << 8) | (uint32_t)code[m->pc + 3];
	primary = word >> 26;
	rt = (word >> 21) & 31U;
	ra = (word >> 16) & 31U;
	rb = (word >> 11) & 31U;

	/* addi: rt = (ra or 0) + signed immediate. */
	if (primary == 14) {
		m->gpr[rt] = ((ra == 0) ? 0 : m->gpr[ra]) + (uint64_t)low_signed(word);
		m->pc += 4;
		return 0;
	}

	/* xori: ra = rs xor the immediate. */
	if (primary == 26) {
		m->gpr[ra] = m->gpr[rt] ^ (uint64_t)(word & 0xFFFFU);
		m->pc += 4;
		return 0;
	}

	/* rlwinm: rotate the low word left and keep the bits begin to end (counted from the most significant of the word). */
	if (primary == 21) {
		shift = (word >> 11) & 31U;
		begin = (word >> 6) & 31U;
		end = (word >> 1) & 31U;
		rotated = (uint32_t)m->gpr[rt];
		if (shift != 0)
			rotated = (rotated << shift) | (rotated >> (32 - shift));

		mask = (0xFFFFFFFFU >> begin);
		if (begin <= end)
			mask &= (0xFFFFFFFFU << (31 - end));
		else
			mask |= (0xFFFFFFFFU << (31 - end));

		m->gpr[ra] = (uint64_t)(rotated & mask);
		m->pc += 4;
		return 0;
	}

	/* bc with always (BO 20), BI 31 and a link: the form that reads the program counter into the link register. */
	if (primary == 16) {
		if (((word >> 21) & 31U) != 20U || ((word >> 16) & 31U) != 31U || (word & 3U) != 1U)
			return -1;

		displacement = (int64_t)(int16_t)(word & 0xFFFCU);
		m->lr = (uint64_t)m->pc + 4;
		m->pc = (uint32_t)((int64_t)m->pc + displacement);
		return 0;
	}

	/* bctr: the target is the count register. */
	if (primary == 19 && ((word >> 1) & 0x3FFU) == 528U) {
		m->pc = (uint32_t)m->ctr;
		return 1;
	}

	if (primary != 31)
		return -1;

	/* The instructions of the extended opcode 31. */
	extended = (word >> 1) & 0x3FFU;
	special = ra | (rb << 5);
	if (extended == 19) {
		/* mfcr: the condition register in the low word. */
		m->gpr[rt] = (uint64_t)m->cr;
	} else if (extended == 339 && special == 8) {
		/* mflr. */
		m->gpr[rt] = m->lr;
	} else if (extended == 467 && special == 8) {
		/* mtlr. */
		m->lr = m->gpr[rt];
	} else if (extended == 467 && special == 9) {
		/* mtctr. */
		m->ctr = m->gpr[rt];
	} else if (extended == 23) {
		/* lwzx: a word at the address ra (or 0) plus rb, zero extended; the memory is the code. */
		address = ((ra == 0) ? 0 : m->gpr[ra]) + m->gpr[rb];
		if (address + 4 > size)
			return -1;

		m->gpr[rt] = ((uint64_t)code[address] << 24) | ((uint64_t)code[address + 1] << 16) | ((uint64_t)code[address + 2] << 8) | (uint64_t)code[address + 3];
	} else if (extended == 986) {
		/* extsw: the low word sign extended. */
		m->gpr[ra] = (uint64_t)(int64_t)(int32_t)(uint32_t)m->gpr[rt];
	} else if (extended == 266) {
		/* add. */
		m->gpr[rt] = m->gpr[ra] + m->gpr[rb];
	} else {
		return -1;
	}

	m->pc += 4;
	return 0;
}

/* Checks the text of the value of every condition of the two fields, and runs it on the machine over every value of the field. */
static void
test_condition_values(void)
{
	static const char *const expected_names[8] = {
		"lt", "ge", "gt", "le", "eq", "ne", "un", "nu"
	};
	static const unsigned expected_rotate[8] = {
		1, 1, 2, 2, 3, 3, 4, 4
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf text;
	static uint32_t words[CODE_WORDS_MAX];
	static unsigned char code[CODE_WORDS_MAX * 4];
	struct machine m;
	char expected_line[64];
	unsigned long failures_before;
	unsigned count;
	unsigned condition;
	unsigned field;
	unsigned nibble;
	unsigned index;
	unsigned start;
	unsigned steps;
	int is_64;
	int result;
	int has_invert;
	uint32_t noise;
	uint32_t shift;

	/* The two CPUs write the same text for a value. */
	for (is_64 = 0;
	     is_64 <= 1;
	     is_64++) {
		for (field = 0;
		     field < 2;
		     field++) {
			for (condition = 0;
			     condition < 8;
			     condition++) {
				fixture_open(&fx, is_64);
				block = cg_block_new(&fx.func);
				add(block, PPC_SETCC, reg(PPC_R3, 4), imm(field), imm(condition), cg_opd_none());
				add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
				write_function(&fx, &text);

				/* The text: mfcr, a rotate that brings the bit (4 * field + the bit of the condition, plus one) to the lowest place, and an xori for the negative conditions. */
				has_invert = (condition & 1U) != 0;
				sprintf(expected_line, "\tmfcr\t%%r3\n\trlwinm\t%%r3, %%r3, %u, 31, 31\n", (4 * field + expected_rotate[condition]) & 31U);
				CHECK(strstr((const char *)text.data, expected_line) != NULL);
				if (has_invert)
					CHECK(strstr((const char *)text.data, "\txori\t%r3, %r3, 1\n") != NULL);
				else
					CHECK(strstr((const char *)text.data, "xori") == NULL);

				/* Assembles the text; the machine runs the words from the first instruction of block 0 to the return. */
				count = check_assembles(expected_names[condition], (const char *)text.data, fx.target, 1, words, CODE_WORDS_MAX);
				for (index = 0;
				     index < count;
				     index++) {
					code[index * 4] = (unsigned char)(words[index] >> 24);
					code[index * 4 + 1] = (unsigned char)(words[index] >> 16);
					code[index * 4 + 2] = (unsigned char)(words[index] >> 8);
					code[index * 4 + 3] = (unsigned char)words[index];
				}

				start = 0;
				if (is_64)
					start = 8;

				failures_before = check_failures;
				for (nibble = 0; nibble < 16; nibble++) {
					memset(&m, 0, sizeof(m));
					m.pc = start * 1;
					noise = 0xA5C3F00FU;
					shift = 28 - 4 * field;
					m.cr = (noise & ~(0xFU << shift)) | ((uint32_t)nibble << shift);
					m.gpr[3] = 0xDEADBEEFU;

					/* Runs until the return. */
					steps = 0;
					result = 0;
					while (steps < 20 && result == 0 && ((size_t)m.pc + 4 <= (size_t)count * 4) && words[m.pc / 4] != 0x4E800020U) {
						result = machine_step(&m, code, (size_t)count * 4);
						steps++;
					}

					CHECK_I64(result, 0);
					CHECK_U64(m.gpr[3], (uint64_t)condition_holds(condition, nibble));
				}

				if (check_failures != failures_before)
					printf("  in case condition %s of field %u (%s)\n", expected_names[condition], field, is_64 ? "64" : "32");

				zc_buf_free(&text);
				fixture_close(&fx);
			}
		}
	}
}

/* Returns the word of "li %r3, value" for comparing the first word of a block the jump table goes to. */
static uint32_t
word_li_r3(
	unsigned value)
{
	/* addi rt=3, ra=0, immediate. */
	return (14U << 26) | (3U << 21) | (value & 0xFFFFU);
}

/*
 * Checks the jump through a table of block offsets: the text of the table, then the sequence run on the machine for every
 * index, which must reach the first word of the block the table names (each target block begins with a different "li %r3"), with the
 * link register the same as before and a table that has a backward entry.
 */
static void
test_table_jump(void)
{
	static const char *const expected_64[] = {
		"\taddis\t%r2, %r12, (.TOC.-f)@ha",
		"\taddi\t%r2, %r2, (.TOC.-f)@l",
		"\t.localentry\tf, .-f",
		".L@.0:",
		"\tli\t%r3, 100",
		"\tbl\tsym_g",
		"\tnop",
		".L@.1:",
		"\tslwi\t%r0, %r4, 2",
		"\tmflr\t%r11",
		"\tbcl\t20, 31, .+4",
		"\tmflr\t%r12",
		"\tmtlr\t%r11",
		"\taddi\t%r12, %r12, 32",
		"\tlwzx\t%r0, %r12, %r0",
		"\textsw\t%r0, %r0",
		"\tadd\t%r0, %r0, %r12",
		"\tmtctr\t%r0",
		"\tbctr",
		".L@.j0:",
		"\t.long\t.L@.0-.L@.j0",
		"\t.long\t.L@.2-.L@.j0",
		"\t.long\t.L@.3-.L@.j0",
		"\t.long\t.L@.0-.L@.j0",
		"\t.long\t.L@.2-.L@.j0",
		".L@.2:",
		"\tli\t%r3, 102",
		"\tblr",
		".L@.3:",
		"\tli\t%r3, 103",
		"\tblr",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf text;
	static uint32_t words[CODE_WORDS_MAX];
	static unsigned char code[CODE_WORDS_MAX * 4];
	struct machine m;
	static const unsigned entries[5] = { 0, 2, 3, 0, 2 };
	static const unsigned expected_value[5] = { 100, 102, 103, 100, 102 };
	unsigned count;
	unsigned index;
	unsigned start;
	unsigned entry_words;
	unsigned steps;
	int is_64;
	int result;
	uint32_t target_word;

	for (is_64 = 0;
	     is_64 <= 1;
	     is_64++) {
		/* Block 0 loads a value, makes a call (so the function has a link register to keep) and falls into block 1, the table jump; the table has a backward entry to block 0, and blocks 2 and 3 are after it. */
		fixture_open(&fx, is_64);
		block = cg_block_new(&fx.func);
		add(block, PPC_LI, reg(PPC_R3, 4), imm(100), cg_opd_none(), cg_opd_none());
		add(block, PPC_BL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), imm(0), cg_opd_none(), cg_opd_none());
		add(block, PPC_NOP_AFTER_CALL, cg_opd_none(), cg_opd_none(), cg_opd_none(), cg_opd_none());
		block = cg_block_new(&fx.func);
		add(block, PPC_JMP_TABLE, reg(PPC_R4, 4), imm(0), cg_opd_none(), cg_opd_none());
		for (index = 0;
		     index < 5;
		     index++)
			add(block, PPC_JT_TARGET, cg_opd_block(entries[index]), cg_opd_none(), cg_opd_none(), cg_opd_none());

		block = cg_block_new(&fx.func);
		add(block, PPC_LI, reg(PPC_R3, 4), imm(102), cg_opd_none(), cg_opd_none());
		add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
		block = cg_block_new(&fx.func);
		add(block, PPC_LI, reg(PPC_R3, 4), imm(103), cg_opd_none(), cg_opd_none());
		add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());

		/* The 64-bit text is fixed by hand. */
		if (is_64)
			expect_text("table jump text", &fx, expected_64);

		/* Assembles and runs. */
		write_function(&fx, &text);
		count = check_assembles("table jump", (const char *)text.data, fx.target, 1, words, CODE_WORDS_MAX);
		for (index = 0;
		     index < count;
		     index++) {
			code[index * 4] = (unsigned char)(words[index] >> 24);
			code[index * 4 + 1] = (unsigned char)(words[index] >> 16);
			code[index * 4 + 2] = (unsigned char)(words[index] >> 8);
			code[index * 4 + 3] = (unsigned char)words[index];
		}

		/* Block 1 starts after the entry and the three words of block 0 (the load, the call and its nop). */
		entry_words = 0;
		if (is_64)
			entry_words = 2;

		start = (entry_words + 3) * 4;
		for (index = 0;
		     index < 5;
		     index++) {
			memset(&m, 0, sizeof(m));
			m.pc = start;
			m.gpr[4] = index;
			m.lr = 0x12345678UL;

			/* Runs the sequence to the branch through the count register. */
			steps = 0;
			result = 0;
			while (steps < 30 && result == 0) {
				result = machine_step(&m, code, (size_t)count * 4);
				steps++;
			}

			/* The branch was reached, it went to the block the entry names, and the link register is what it was. */
			CHECK_I64(result, 1);
			CHECK_U64(m.lr, 0x12345678UL);
			target_word = 0;
			if ((size_t)m.pc / 4 < count)
				target_word = words[m.pc / 4];

			CHECK_U64(target_word, word_li_r3(expected_value[index]));
		}

		zc_buf_free(&text);
		fixture_close(&fx);
	}
}

/*
 * Builds a function whose first block has a conditional branch of the field and condition to the block
 * after the filler, which is a number of words, and returns it for the caller to write.
 */
static void
build_forward_branch(
	struct emit_fixture *fx,
	unsigned filler_words)
{
	struct cg_block *block;
	unsigned number;

	/* Block 0: a branch over the filler of block 1; block 2 is the target. */
	block = cg_block_new(&fx->func);
	add(block, PPC_BC, imm(0), imm(PPC_CC_EQ), cg_opd_block(2), cg_opd_none());
	add(block, PPC_B, cg_opd_block(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_new(&fx->func);
	for (number = 0;
	     number < filler_words;
	     number++)
		add(block, PPC_LI, reg(PPC_R3, 4), imm(0), cg_opd_none(), cg_opd_none());

	add(block, PPC_B, cg_opd_block(2), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_new(&fx->func);
	add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
}

/* Tells whether text has the far form of a branch to a label: the opposite branch over a jump. */
static int
has_far_form(
	const char *text,
	const char *opposite,
	const char *label)
{
	char pattern[128];

	/* The two lines in a row. */
	sprintf(pattern, "\t%s\t.+8\n\tb\t%s\n", opposite, label);
	return strstr(text, pattern) != NULL;
}

/*
 * Checks the far branches at the edge of the reach of the field: a branch that reaches stays a branch,
 * one word further it is the opposite branch over a jump.  The assembler checks the range of every branch it
 * is given, so a branch left out of reach would not assemble.
 */
static void
test_far_branches(void)
{
	struct emit_fixture fx;
	struct zc_buf text;
	static uint32_t words[CODE_WORDS_MAX];
	struct cg_block *block;
	char label[64];
	char far_label[96];
	unsigned count;
	unsigned filler;
	unsigned number;

	/* Forward: the target block starts at word 1 + filler (the jump of block 0 to the next block is not written): 8191 words away is the furthest, 8192 is out. */
	fixture_open(&fx, 0);
	build_forward_branch(&fx, 8190);
	write_function(&fx, &text);
	sprintf(label, ".L%u.2", (unsigned)fx.function_symbol);
	CHECK(strstr((const char *)text.data, "\tbeq\t") != NULL);
	CHECK(!has_far_form((const char *)text.data, "bne", label));
	count = check_assembles("forward near", (const char *)text.data, fx.target, 0, words, CODE_WORDS_MAX);
	CHECK_U64(count, 1 + 8190 + 1);
	zc_buf_free(&text);
	fixture_close(&fx);

	fixture_open(&fx, 0);
	build_forward_branch(&fx, 8191);
	write_function(&fx, &text);
	sprintf(label, ".L%u.2", (unsigned)fx.function_symbol);
	CHECK(has_far_form((const char *)text.data, "bne", label));
	count = check_assembles("forward far", (const char *)text.data, fx.target, 0, words, CODE_WORDS_MAX);
	CHECK_U64(count, 2 + 8191 + 1);
	zc_buf_free(&text);
	fixture_close(&fx);

	/* Backward: the branch is the first word of block 1 after a filler of block 0; 8192 words back is the furthest. */
	for (filler = 8192;
	     filler <= 8193;
	     filler++) {
		fixture_open(&fx, 1);
		block = cg_block_new(&fx.func);
		for (number = 0;
		     number < filler;
		     number++)
			add(block, PPC_LI, reg(PPC_R3, 4), imm(0), cg_opd_none(), cg_opd_none());

		block = cg_block_new(&fx.func);
		add(block, PPC_BC, imm(1), imm(PPC_CC_NE), cg_opd_block(0), cg_opd_none());
		add(block, PPC_B, cg_opd_block(2), cg_opd_none(), cg_opd_none(), cg_opd_none());
		block = cg_block_new(&fx.func);
		add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
		write_function(&fx, &text);
		sprintf(label, "\tbne\t%%cr1, .L%u.0\n", (unsigned)fx.function_symbol);
		sprintf(far_label, "\tbeq\t%%cr1, .+8\n\tb\t.L%u.0\n", (unsigned)fx.function_symbol);
		if (filler == 8192) {
			CHECK(strstr((const char *)text.data, label) != NULL);
			CHECK(strstr((const char *)text.data, far_label) == NULL);
		} else {
			CHECK(strstr((const char *)text.data, label) == NULL);
			CHECK(strstr((const char *)text.data, far_label) != NULL);
		}

		check_assembles("backward", (const char *)text.data, fx.target, 0, words, CODE_WORDS_MAX);
		zc_buf_free(&text);
		fixture_close(&fx);
	}
}

/* Checks that a far branch moves the blocks after it, which puts an earlier branch out of reach: both are far. */
static void
test_far_branch_chain(void)
{
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf text;
	static uint32_t words[CODE_WORDS_MAX];
	char first_label[32];
	char second_label[32];
	unsigned count;
	unsigned number;

	/*
	 * Block 0 has a branch at word 0 to block 3; block 1 has a branch at word 1 to block 4; block 2 fills the space.
	 * Block 3 starts at word 8191 when nothing is far, so the first branch just reaches; block 4 is two words after,
	 * which puts the second branch (8192 words away) out of reach.  Once the second is two words, block 3 moves to word 8192
	 * and the first goes out of reach too.
	 */
	fixture_open(&fx, 0);
	block = cg_block_new(&fx.func);
	add(block, PPC_BC, imm(0), imm(PPC_CC_EQ), cg_opd_block(3), cg_opd_none());
	add(block, PPC_B, cg_opd_block(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_new(&fx.func);
	add(block, PPC_BC, imm(0), imm(PPC_CC_NE), cg_opd_block(4), cg_opd_none());
	add(block, PPC_B, cg_opd_block(2), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_new(&fx.func);
	for (number = 0;
	     number < 8189;
	     number++)
		add(block, PPC_LI, reg(PPC_R3, 4), imm(0), cg_opd_none(), cg_opd_none());

	add(block, PPC_B, cg_opd_block(3), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_new(&fx.func);
	add(block, PPC_LI, reg(PPC_R3, 4), imm(1), cg_opd_none(), cg_opd_none());
	add(block, PPC_LI, reg(PPC_R3, 4), imm(2), cg_opd_none(), cg_opd_none());
	add(block, PPC_B, cg_opd_block(4), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_new(&fx.func);
	add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());

	write_function(&fx, &text);
	sprintf(first_label, ".L%u.3", (unsigned)fx.function_symbol);
	sprintf(second_label, ".L%u.4", (unsigned)fx.function_symbol);
	CHECK(has_far_form((const char *)text.data, "bne", first_label));
	CHECK(has_far_form((const char *)text.data, "beq", second_label));
	count = check_assembles("far chain", (const char *)text.data, fx.target, 0, words, CODE_WORDS_MAX);
	CHECK_U64(count, 2 + 2 + 8189 + 2 + 1);
	zc_buf_free(&text);
	fixture_close(&fx);
}

/* Checks that the far form is decided for each branch alone: a branch that reaches stays one when a later block's first branch is far. */
static void
test_far_branch_flags(void)
{
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf text;
	static uint32_t words[CODE_WORDS_MAX];
	char near_line[64];
	char far_line[96];
	unsigned number;

	/* Block 0: a branch to block 1 (the next block, in reach); block 1: a branch to block 3 over 8200 words of block 2 (out of reach). */
	fixture_open(&fx, 0);
	block = cg_block_new(&fx.func);
	add(block, PPC_BC, imm(0), imm(PPC_CC_EQ), cg_opd_block(1), cg_opd_none());
	add(block, PPC_B, cg_opd_block(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_new(&fx.func);
	add(block, PPC_BC, imm(0), imm(PPC_CC_LT), cg_opd_block(3), cg_opd_none());
	add(block, PPC_B, cg_opd_block(2), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_new(&fx.func);
	for (number = 0;
	     number < 8200;
	     number++)
		add(block, PPC_LI, reg(PPC_R3, 4), imm(0), cg_opd_none(), cg_opd_none());

	add(block, PPC_B, cg_opd_block(3), cg_opd_none(), cg_opd_none(), cg_opd_none());
	block = cg_block_new(&fx.func);
	add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
	write_function(&fx, &text);
	sprintf(near_line, "\tbeq\t.L%u.1\n", (unsigned)fx.function_symbol);
	sprintf(far_line, "\tbge\t.+8\n\tb\t.L%u.3\n", (unsigned)fx.function_symbol);
	CHECK(strstr((const char *)text.data, near_line) != NULL);
	CHECK(strstr((const char *)text.data, far_line) != NULL);
	check_assembles("far flags", (const char *)text.data, fx.target, 0, words, CODE_WORDS_MAX);
	zc_buf_free(&text);
	fixture_close(&fx);
}

/* Checks that a far branch counts as two words in the distance of the branch over it: a branch that reaches only when the far one is two words. */
static void
test_far_branch_size(void)
{
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf text;
	static uint32_t words[CODE_WORDS_MAX];
	char near_line[64];
	unsigned filler;
	unsigned number;
	int is_near;

	/*
	 * Block 0 has a branch at word 0 to block 3; block 1 has a branch at word 1 to block 4, which is further than the reach (block 3 has
	 * ten words), so it is far and two words; block 2 is the filler.  Block 3 starts at word 3 + filler: the first branch reaches
	 * for a filler of 8188 and not for 8189.
	 */
	for (filler = 8188;
	     filler <= 8189;
	     filler++) {
		fixture_open(&fx, 0);
		block = cg_block_new(&fx.func);
		add(block, PPC_BC, imm(0), imm(PPC_CC_EQ), cg_opd_block(3), cg_opd_none());
		add(block, PPC_B, cg_opd_block(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
		block = cg_block_new(&fx.func);
		add(block, PPC_BC, imm(0), imm(PPC_CC_NE), cg_opd_block(4), cg_opd_none());
		add(block, PPC_B, cg_opd_block(2), cg_opd_none(), cg_opd_none(), cg_opd_none());
		block = cg_block_new(&fx.func);
		for (number = 0;
		     number < filler;
		     number++)
			add(block, PPC_LI, reg(PPC_R3, 4), imm(0), cg_opd_none(), cg_opd_none());

		block = cg_block_new(&fx.func);
		for (number = 0;
		     number < 10;
		     number++)
			add(block, PPC_LI, reg(PPC_R3, 4), imm(0), cg_opd_none(), cg_opd_none());

		block = cg_block_new(&fx.func);
		add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
		write_function(&fx, &text);
		sprintf(near_line, "\tbeq\t.L%u.3\n", (unsigned)fx.function_symbol);
		is_near = (strstr((const char *)text.data, near_line) != NULL);
		CHECK_I64(is_near, filler == 8188);
		check_assembles("far size", (const char *)text.data, fx.target, 0, words, CODE_WORDS_MAX);
		zc_buf_free(&text);
		fixture_close(&fx);
	}
}

/*
 * Checks that the words of the expansions count in the distance of a branch: the value of a condition
 * is two words (three when the condition is a negative one), a jump through a table is ten words on
 * the 32-bit CPU and eleven on the 64-bit one, and each entry of the table is one.
 */
static void
test_far_branch_counts(void)
{
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf text;
	static uint32_t words[CODE_WORDS_MAX];
	char label[32];
	char far_label[64];
	unsigned filler;
	unsigned reach;
	unsigned number;
	int is_64;
	int is_far;

	/* Block 1 holds a value of a condition (2 words), a negative one (3 words) and the filler; the branch at word 0 reaches block 2 at 8191 words at most. */
	for (filler = 8185;
	     filler <= 8186;
	     filler++) {
		fixture_open(&fx, 0);
		block = cg_block_new(&fx.func);
		add(block, PPC_BC, imm(0), imm(PPC_CC_EQ), cg_opd_block(2), cg_opd_none());
		add(block, PPC_B, cg_opd_block(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
		block = cg_block_new(&fx.func);
		add(block, PPC_SETCC, reg(PPC_R3, 4), imm(0), imm(PPC_CC_LT), cg_opd_none());
		add(block, PPC_SETCC, reg(PPC_R3, 4), imm(1), imm(PPC_CC_GE), cg_opd_none());
		for (number = 0;
		     number < filler;
		     number++)
			add(block, PPC_LI, reg(PPC_R3, 4), imm(0), cg_opd_none(), cg_opd_none());

		add(block, PPC_B, cg_opd_block(2), cg_opd_none(), cg_opd_none(), cg_opd_none());
		block = cg_block_new(&fx.func);
		add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
		write_function(&fx, &text);
		sprintf(far_label, "\tbne\t.+8\n\tb\t.L%u.2\n", (unsigned)fx.function_symbol);
		is_far = (strstr((const char *)text.data, far_label) != NULL);
		CHECK_I64(is_far, filler == 8186);
		check_assembles("setcc counts", (const char *)text.data, fx.target, 0, words, CODE_WORDS_MAX);
		zc_buf_free(&text);
		fixture_close(&fx);
	}

	/* Block 1 is a jump through a table of two entries, then block 2 is the filler and block 3 one word; the branch at word 0 goes to block 4. */
	for (is_64 = 0;
	     is_64 <= 1;
	     is_64++) {
		for (reach = 0;
		     reach <= 1;
		     reach++) {
			filler = 8177 - (unsigned)is_64 + reach;
			fixture_open(&fx, is_64);
			block = cg_block_new(&fx.func);
			add(block, PPC_BC, imm(0), imm(PPC_CC_EQ), cg_opd_block(4), cg_opd_none());
			add(block, PPC_B, cg_opd_block(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
			block = cg_block_new(&fx.func);
			add(block, PPC_JMP_TABLE, reg(PPC_R3, 4), imm(0), cg_opd_none(), cg_opd_none());
			add(block, PPC_JT_TARGET, cg_opd_block(2), cg_opd_none(), cg_opd_none(), cg_opd_none());
			add(block, PPC_JT_TARGET, cg_opd_block(3), cg_opd_none(), cg_opd_none(), cg_opd_none());
			block = cg_block_new(&fx.func);
			for (number = 0;
			     number < filler;
			     number++)
				add(block, PPC_LI, reg(PPC_R3, 4), imm(0), cg_opd_none(), cg_opd_none());

			block = cg_block_new(&fx.func);
			add(block, PPC_LI, reg(PPC_R3, 4), imm(0), cg_opd_none(), cg_opd_none());
			block = cg_block_new(&fx.func);
			add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none(), cg_opd_none());
			write_function(&fx, &text);
			sprintf(label, "\tbeq\t.L%u.4\n", (unsigned)fx.function_symbol);
			is_far = (strstr((const char *)text.data, label) == NULL);
			CHECK_I64(is_far, reach);
			check_assembles("table counts", (const char *)text.data, fx.target, 0, words, CODE_WORDS_MAX);
			zc_buf_free(&text);
			fixture_close(&fx);
		}
	}
}

int
main(void)
{
	test_register_names();
	test_entries();
	test_integer_registers();
	test_integer_immediates();
	test_compares();
	test_memory();
	test_floating();
	test_linkage();
	test_symbols();
	test_branches();
	test_condition_values();
	test_table_jump();
	test_far_branches();
	test_far_branch_chain();
	test_far_branch_flags();
	test_far_branch_size();
	test_far_branch_counts();
	return check_report("test_ppc_emit");
}
