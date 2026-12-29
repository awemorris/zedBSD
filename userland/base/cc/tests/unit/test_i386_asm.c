/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of inline assembly on i386: the expansion of a template into
 * text, the text a C statement becomes at -O0 and -O1, its assembly by the
 * tools, and the bytes the assembly makes.
 *
 * Every expectation is worked out by hand from the rules of the template and
 * of the constraint letters and from the instruction set: the registers a
 * letter names, and the encoding of each instruction from the instruction
 * set reference (pause is F3 90, cld is FC, rep movsl is F3 A5, rep stosl is
 * F3 AB, xchg r/m32, r32 is 87 /r with the ModRM byte 00 reg rm for a
 * register in memory).
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "lib/zc_obj.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "fe/fe.h"
#include "i386/i386.h"
#include "tests/unit/fe_testlib.h"
#include "tests/i386dec.h"

/*
 * One template written by hand: its text, whether it is basic, its operands
 * and the text the emitter writes for it.
 */
struct template_case {
	const char *name;
	const char *text;
	int is_basic;
	unsigned operand_count;
	const struct cg_asm_operand *operands;
	const char *expected;
};

/* No operands. */
static const struct cg_asm_operand no_operands[1] = {
	{ CG_ASM_IMM, 0, 0, 0 }
};

/* eax (4 bytes) and ecx (4 bytes). */
static const struct cg_asm_operand eax_ecx[2] = {
	{ CG_ASM_REG, I386_EAX, 4, 0 }, { CG_ASM_REG, I386_ECX, 4, 0 }
};

/* esi (4 bytes). */
static const struct cg_asm_operand esi_only[1] = {
	{ CG_ASM_REG, I386_ESI, 4, 0 }
};

/* edx (1 byte). */
static const struct cg_asm_operand dl_byte[1] = {
	{ CG_ASM_REG, I386_EDX, 1, 0 }
};

/* eax (4 bytes) and the memory at edx. */
static const struct cg_asm_operand eax_memory[2] = {
	{ CG_ASM_REG, I386_EAX, 4, 0 }, { CG_ASM_MEM, I386_EDX, 4, 0 }
};

/* ebx (4 bytes) and the constant 5. */
static const struct cg_asm_operand ebx_five[2] = {
	{ CG_ASM_REG, I386_EBX, 4, 0 }, { CG_ASM_IMM, 0, 0, 5 }
};

/* ebx (4 bytes) and the constant -3. */
static const struct cg_asm_operand ebx_minus_three[2] = {
	{ CG_ASM_REG, I386_EBX, 4, 0 }, { CG_ASM_IMM, 0, 0, -3 }
};

/* eax (4 bytes). */
static const struct cg_asm_operand eax_only[1] = {
	{ CG_ASM_REG, I386_EAX, 4, 0 }
};

/* Eleven operands: ten constants and edi at number 10. */
static const struct cg_asm_operand eleven[11] = {
	{ CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 },
	{ CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 },
	{ CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_REG, I386_EDI, 4, 0 }
};

/*
 * The templates and the text each one becomes.  A basic text is written as it
 * is; an extended one has its % forms replaced, and either way the line
 * ends with a newline that is not doubled.
 */
static const struct template_case template_cases[] = {
	{ "plain", "cpuid", 0, 0, no_operands, "\tcpuid\n" },
	{ "empty extended", "", 0, 0, no_operands, "" },
	{ "empty basic", "", 1, 0, no_operands, "" },
	{ "basic", "pause", 1, 0, no_operands, "\tpause\n" },
	{ "basic keeps the percent", "movl %eax, %ebx", 1, 0, no_operands, "\tmovl %eax, %ebx\n" },
	{ "two registers", "movl %1, %0", 0, 2, eax_ecx, "\tmovl %ecx, %eax\n" },
	{ "modifiers", "x %k0 %w0 %0", 0, 1, esi_only, "\tx %esi %si %esi\n" },
	{ "byte modifier", "x %b0 %0", 0, 1, dl_byte, "\tx %dl %dl\n" },
	{ "word of a byte register", "x %k0 %w0", 0, 1, dl_byte, "\tx %edx %dx\n" },
	{ "memory", "movl %1, %0", 0, 2, eax_memory, "\tmovl (%edx), %eax\n" },
	{ "constant", "addl %1, %0", 0, 2, ebx_five, "\taddl $5, %ebx\n" },
	{ "bare constant", "movl $%c1, %0", 0, 2, ebx_minus_three, "\tmovl $-3, %ebx\n" },
	{ "double percent", "movl %%gs:0, %0", 0, 1, eax_only, "\tmovl %gs:0, %eax\n" },
	{ "two lines", "cld\n\trep movsl", 0, 0, no_operands, "\tcld\n\trep movsl\n" },
	{ "newline at the end", "nop\n", 0, 0, no_operands, "\tnop\n" },
	{ "two digit number", "x %10", 0, 11, eleven, "\tx %edi\n" }
};

/*
 * Compiles source for i386 into assembly text: 0, or -1.
 *
 * The caller closes the unit with fe_test_close and frees the text, which ends with a NUL that is not part of the assembly.
 */
static int
compile_to_text(
	struct fe_test_unit *unit,
	const char *source,
	int optimize,
	struct zc_buf *text)
{
	int status;

	/* Translates the program and checks the IR. */
	status = fe_test_open(unit, "i386", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	status = fe_test_compile(unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  translation failed: %s", source);
		fe_test_close(unit);
		return -1;
	}

	status = ir_verify(&unit->module, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(unit);
		return -1;
	}

	/* The optimizer works on the module the front end made. */
	if (optimize != 0)
		ir_opt_run(&unit->module, 1);

	/* Writes the assembly of every function. */
	zc_buf_init(text);
	status = cg_compile(&unit->module, optimize, text, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		zc_buf_free(text);
		fe_test_close(unit);
		return -1;
	}

	/* The text ends with a NUL, which the callers that search it need and which is not part of the assembly. */
	zc_buf_putc(text, 0);
	return 0;
}

/*
 * Checks that the pieces appear in the text in the order given, each after the end of the one before.
 */
static void
expect_in_order(
	const char *name,
	const char *text,
	const char *const *pieces)
{
	const char *position;
	const char *found;
	unsigned number;

	position = text;
	for (number = 0;
	     pieces[number] != NULL;
	     number++) {
		found = strstr(position, pieces[number]);
		CHECK(found != NULL);
		if (found == NULL) {
			printf("  in %s: missing or out of order: %s\n", name, pieces[number]);
			return;
		}

		position = found + strlen(pieces[number]);
	}
}

/*
 * Returns the offset of the byte string in the code, or -1.
 */
static long
find_bytes(
	const unsigned char *code,
	size_t code_length,
	const unsigned char *bytes,
	size_t length)
{
	size_t index;

	for (index = 0;
	     index + length <= code_length;
	     index++) {
		if (memcmp(code + index, bytes, length) == 0)
			return (long)index;
	}

	return -1;
}

/*
 * Assembles the text, and checks that each byte string of the list is in the code.
 *
 * The decoder written for the tests knows no string instruction, no repeat prefix and no pause, so the bytes of those are looked for as they
 * are; the code of a statement that holds instructions it knows is decoded by the caller.
 */
static void
expect_bytes(
	const char *name,
	struct fe_test_unit *unit,
	const struct zc_buf *text,
	const char *const *byte_strings,
	const unsigned *byte_lengths)
{
	struct zc_obj obj;
	const struct zc_obj_section *section;
	unsigned number;
	int status;

	zc_obj_init(&obj, &zc_target_i386);
	status = as_assemble("unit.s", (const char *)text->data, text->length - 1, &zc_target_i386, &obj, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  in %s: the text does not assemble\n", name);
		zc_obj_free(&obj);
		return;
	}

	section = zc_obj_section_at(&obj, zc_obj_find_section(&obj, ".text"));
	for (number = 0;
	     byte_strings[number] != NULL;
	     number++) {
		CHECK(find_bytes((const unsigned char *)section->data.data, section->data.length,
		    (const unsigned char *)byte_strings[number], byte_lengths[number]) >= 0);
		if (find_bytes((const unsigned char *)section->data.data, section->data.length,
		    (const unsigned char *)byte_strings[number], byte_lengths[number]) < 0)
			printf("  in %s: bytes %u not in the code\n", name, number);
	}

	zc_obj_free(&obj);
}

/*
 * Assembles the text and checks that every instruction of the code decodes, and that the list of decoded texts has each wanted text.
 */
static void
expect_decodes(
	const char *name,
	struct fe_test_unit *unit,
	const struct zc_buf *text,
	const char *const *wanted)
{
	struct zc_obj obj;
	const struct zc_obj_section *section;
	const unsigned char *code;
	char decoded[128];
	unsigned found[8];
	size_t position;
	unsigned inst_length;
	unsigned number;
	int status;

	memset(found, 0, sizeof(found));
	zc_obj_init(&obj, &zc_target_i386);
	status = as_assemble("unit.s", (const char *)text->data, text->length - 1, &zc_target_i386, &obj, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  in %s: the text does not assemble\n", name);
		zc_obj_free(&obj);
		return;
	}

	section = zc_obj_section_at(&obj, zc_obj_find_section(&obj, ".text"));
	code = (const unsigned char *)section->data.data;
	position = 0;
	while (position < section->data.length) {
		status = i386dec_decode(code + position, section->data.length - position, decoded, sizeof(decoded), &inst_length);
		CHECK_I64(status, 0);
		if (status != 0) {
			printf("  in %s: offset %lu is not decoded\n", name, (unsigned long)position);
			break;
		}

		for (number = 0;
		     wanted[number] != NULL;
		     number++) {
			if (strcmp(decoded, wanted[number]) == 0)
				found[number] = 1;
		}

		position += inst_length;
	}

	for (number = 0;
	     wanted[number] != NULL;
	     number++) {
		CHECK(found[number]);
		if (!found[number])
			printf("  in %s: no instruction \"%s\"\n", name, wanted[number]);
	}

	zc_obj_free(&obj);
}

/*
 * Checks the expansion of the templates: what i386_emit_asm writes for each.
 *
 * Values referenced: GCC 14 manual, Extended-Asm.html (the public user
 * documentation): %% is one %, an operand is written by %N, and the
 * modifiers k, w, b and c.
 */
static void
test_template_expansion(void)
{
	struct zc_buf out;
	struct cg_asm description;
	unsigned count;
	unsigned number;

	count = (unsigned)(sizeof(template_cases) / sizeof(template_cases[0]));
	for (number = 0;
	     number < count;
	     number++) {
		memset(&description, 0, sizeof(description));
		description.text = template_cases[number].text;
		description.is_basic = template_cases[number].is_basic;
		description.operand_count = template_cases[number].operand_count;
		description.operands = template_cases[number].operands;

		zc_buf_init(&out);
		i386_emit_asm(&description, &out);
		zc_buf_putc(&out, 0);
		CHECK_STR((const char *)out.data, template_cases[number].expected);
		if (strcmp((const char *)out.data, template_cases[number].expected) != 0)
			printf("  in case %s\n", template_cases[number].name);

		zc_buf_free(&out);
	}
}

/*
 * Checks the text of C statements at -O0 and -O1: the instruction in its place, and that every text assembles to the bytes worked out by hand.
 *
 * Values referenced: [SDM2] Vol.2 XCHG (87 /r is xchg r/m32, r32; the ModRM byte of a register in the memory at ecx is mod 00, reg the
 * register, r/m 001, so eax into (%ecx) is 87 01) and PAUSE (F3 90).
 */
static void
test_text_of_statements(void)
{
	static const char *const exchange_source =
		"unsigned f(volatile unsigned *word){unsigned previous = 1U;"
		"__asm__ volatile(\"xchgl %0, %1\":\"+r\"(previous),\"+m\"(*word)::\"memory\");return previous;}\n";
	static const char *const pause_source =
		"void f(void){__asm__ volatile(\"pause\":::\"memory\");}\n";
	static const char *const empty_source =
		"void f(void){__asm__ volatile(\"\":::\"memory\");}\n";
	static const char *const add_source =
		"int f(int x){__asm__(\"addl $%c1, %0\":\"+r\"(x):\"i\"(40));return x;}\n";
	static const char *const saves_source =
		"void f(void){__asm__ volatile(\"nop\":::\"ebx\",\"esi\",\"edi\");}\n";
	static const char *const exchange_pieces[] = {
		"\txchgl ", NULL
	};
	static const char *const pause_pieces[] = {
		"\tpause\n", NULL
	};
	static const char *const add_pieces[] = {
		"\taddl $40, %eax\n", NULL
	};
	static const char *const save_pieces[] = {
		"\tmovl\t%ebx, -4(%ebp)\n", "\tmovl\t%esi, -8(%ebp)\n", "\tmovl\t%edi, -12(%ebp)\n", "\tnop\n",
		"\tmovl\t-4(%ebp), %ebx\n", "\tmovl\t-8(%ebp), %esi\n", "\tmovl\t-12(%ebp), %edi\n", NULL
	};
	static const char *const exchange_decoded[] = {
		"xchgl\t%eax, (%ecx)", NULL
	};
	static const char *const pause_bytes[] = {
		"\xF3\x90", NULL
	};
	static const unsigned pause_lengths[] = { 2 };
	static const char *const add_decoded[] = {
		"addl\t$40, %eax", NULL
	};
	struct fe_test_unit unit;
	struct zc_buf text;
	int optimize;
	int status;

	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		/* The exchange: the value of the output is in a register and the word is the memory of the address register. */
		status = compile_to_text(&unit, exchange_source, optimize, &text);
		if (status == 0) {
			expect_in_order("exchange", (const char *)text.data, exchange_pieces);
			if (optimize != 0)
				expect_decodes("exchange", &unit, &text, exchange_decoded);

			zc_buf_free(&text);
			fe_test_close(&unit);
		}

		status = compile_to_text(&unit, pause_source, optimize, &text);
		if (status == 0) {
			expect_in_order("pause", (const char *)text.data, pause_pieces);
			expect_bytes("pause", &unit, &text, pause_bytes, pause_lengths);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}

		status = compile_to_text(&unit, add_source, optimize, &text);
		if (status == 0) {
			expect_in_order("add", (const char *)text.data, add_pieces);
			expect_decodes("add", &unit, &text, add_decoded);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}

		/* An empty template writes no line: no line holds only the tab. */
		status = compile_to_text(&unit, empty_source, optimize, &text);
		if (status == 0) {
			CHECK(strstr((const char *)text.data, "\t\n") == NULL);
			CHECK(strstr((const char *)text.data, "ret") != NULL);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}

		/* The prologue saves ebx, esi and edi just below the saved ebp, and the epilogue loads them back. */
		status = compile_to_text(&unit, saves_source, optimize, &text);
		if (status == 0) {
			expect_in_order("saves", (const char *)text.data, save_pieces);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}
	}
}

/*
 * Returns 1 when the line before the first occurrence of the template ends with the suffix, and the line after the template starts with the prefix.
 */
static int
neighbours_are(
	const char *text,
	const char *template_text,
	const char *suffix,
	const char *prefix)
{
	const char *found;
	const char *line_end;
	const char *line_start;
	const char *after;
	size_t suffix_length;

	found = strstr(text, template_text);
	if (found == NULL || found == text)
		return 0;

	/* The line before ends just in front of the template's own line break. */
	line_end = found - 1;
	if (*line_end != '\n')
		return 0;

	suffix_length = strlen(suffix);
	line_start = line_end - suffix_length;
	if (line_start < text || memcmp(line_start, suffix, suffix_length) != 0)
		return 0;

	after = found + strlen(template_text);
	return strncmp(after, prefix, strlen(prefix)) == 0;
}

/*
 * Checks the string instructions, whose operands take edi, esi and ecx: the bytes of cld, rep movsl and rep stosl, and the order of the moves around
 * the statement.  A value that is read from a spilled operand is loaded through esi, so the input that must be in esi is moved last (and the
 * output in esi is moved first): the line before the statement ends with a move into esi, and the line after starts with a move out of esi.
 *
 * Values referenced: [SDM2] Vol.2 CLD (FC), MOVS (rep is F3, movsl is A5) and STOS (stosl is AB), and the constraint letters D (edi), S (esi),
 * c (ecx) and a (eax).
 */
static void
test_string_instructions(void)
{
	static const char *const move_source =
		"void *f(void *d, const void *s, unsigned n){void *r = d;"
		"__asm__ volatile(\"cld\\n\\trep movsl\":\"+D\"(d),\"+S\"(s),\"+c\"(n)::\"memory\");return r;}\n";
	static const char *const store_source =
		"void *f(void *d, unsigned v, unsigned n){void *r = d;"
		"__asm__ volatile(\"cld\\n\\trep stosl\":\"+D\"(d),\"+c\"(n):\"a\"(v):\"memory\");return r;}\n";
	static const char *const move_bytes[] = {
		"\xFC\xF3\xA5", NULL
	};
	static const char *const store_bytes[] = {
		"\xFC\xF3\xAB", NULL
	};
	static const unsigned lengths[] = { 3 };
	struct fe_test_unit unit;
	struct zc_buf text;
	int optimize;
	int status;
	int ordered;

	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		status = compile_to_text(&unit, move_source, optimize, &text);
		if (status == 0) {
			expect_bytes("rep movsl", &unit, &text, move_bytes, lengths);
			ordered = neighbours_are((const char *)text.data, "\tcld\n\trep movsl\n", ", %esi", "\tmovl\t%esi, ");
			CHECK(ordered);
			if (!ordered)
				printf("  the moves around rep movsl are not in the order that keeps esi\n");

			zc_buf_free(&text);
			fe_test_close(&unit);
		}

		status = compile_to_text(&unit, store_source, optimize, &text);
		if (status == 0) {
			expect_bytes("rep stosl", &unit, &text, store_bytes, lengths);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}
	}
}

/*
 * Checks the refusals of the front end that are specific to i386: a letter of another target, a modifier that does not exist on i386, an unknown
 * register name and a stack register in the clobbers.
 */
static void
test_refusals(void)
{
	static const struct {
		const char *source;
		const char *message;
	} cases[] = {
		{ "int f(int x){__asm__(\"nop\"::\"x\"(x));return x;}\n", "unsupported asm constraint 'x'" },
		{ "void f(void){__asm__ volatile(\"nop\":::\"rax\");}\n", "unknown asm clobber 'rax'" },
		{ "void f(void){__asm__ volatile(\"nop\":::\"esp\");}\n", "the asm clobber 'esp' is the stack pointer or the frame pointer" },
		{ "void f(void){__asm__ volatile(\"nop\":::\"ebp\");}\n", "the asm clobber 'ebp' is the stack pointer or the frame pointer" },
		{ "int f(int x){__asm__(\"nop %q0\":\"=r\"(x));return x;}\n", "unsupported asm operand modifier 'q'" }
	};
	struct fe_test_unit unit;
	unsigned number;
	int status;

	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++) {
		status = fe_test_open(&unit, "i386", cases[number].source, 0);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		status = fe_test_compile(&unit);
		CHECK_I64(status, -1);
		CHECK(fe_test_diag_contains(&unit, cases[number].message));
		if (!fe_test_diag_contains(&unit, cases[number].message))
			printf("  no message \"%s\" for: %s", cases[number].message, cases[number].source);

		fe_test_close(&unit);
	}
}

/*
 * Checks constraint Q (eax/ebx/ecx/edx) and modifier %h (%ah/%bh/%ch/%dh), plus negative guards.
 */
static void
test_q_and_high_byte(void)
{
	static const char positive_source[] =
		"unsigned char hi_q(unsigned short x) {\n"
		"  unsigned char r;\n"
		"  __asm__(\"movb %h1, %0\" : \"=Q\"(r) : \"Q\"(x));\n"
		"  return r;\n"
		"}\n"
		"void hi_fixed(unsigned short a, unsigned short b, unsigned short c, unsigned short d) {\n"
		"  __asm__ volatile(\"xorb %h0, %h0\" : : \"a\"(a));\n"
		"  __asm__ volatile(\"xorb %h0, %h0\" : : \"b\"(b));\n"
		"  __asm__ volatile(\"xorb %h0, %h0\" : : \"c\"(c));\n"
		"  __asm__ volatile(\"xorb %h0, %h0\" : : \"d\"(d));\n"
		"}\n"
		"int r_uses_extra(int x) {\n"
		"  __asm__ volatile(\"nop\" : \"+r\"(x) : : \"eax\", \"ebx\", \"ecx\", \"edx\");\n"
		"  return x;\n"
		"}\n";
	static const char bad_esi[] =
		"void f(unsigned short x) { __asm__ volatile(\"xorb %h0, %h0\" : : \"S\"(x)); }\n";
	static const char bad_q_exhausted[] =
		"int f(int x) { __asm__ volatile(\"nop\" : : \"Q\"(x) : \"eax\", \"ebx\", \"ecx\", \"edx\"); return x; }\n";
	static const char q_all_free[] =
		"void f(int a, int b, int c, int d, int e, int g) {\n"
		"  __asm__ volatile(\"nop # %h0 %h1 %h2 %h3 %4 %5\" : \"+Q\"(a), \"+Q\"(b), \"+Q\"(c), \"+Q\"(d), \"+r\"(e), \"+r\"(g));\n"
		"}\n";
	static const char q_after_r[] =
		"void f(int a, int b) { __asm__ volatile(\"nop # %0 %h1\" : : \"r\"(a), \"Q\"(b)); }\n";
	static const char *const high_bytes[] = { "%ah", "%bh", "%ch", "%dh" };
	const char *line;
	const char *end;
	const char *found;
	char statement[128];
	size_t length;
	unsigned index;
	struct fe_test_unit unit;
	struct zc_buf text;
	int status;

	/* Positive Q + %h, fixed a/b/c/d + %h, and Guard 3 (r still falls back to esi/edi). */
	status = compile_to_text(&unit, positive_source, 0, &text);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(strstr((const char *)text.data, "xorb %ah, %ah") != NULL);
		CHECK(strstr((const char *)text.data, "xorb %bh, %bh") != NULL);
		CHECK(strstr((const char *)text.data, "xorb %ch, %ch") != NULL);
		CHECK(strstr((const char *)text.data, "xorb %dh, %dh") != NULL);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	/* With every register free the Q operands are in a, b, c and d, each in one, and the r operands in esi and edi. */
	status = compile_to_text(&unit, q_all_free, 0, &text);
	CHECK_I64(status, 0);
	if (status == 0) {
		line = strstr((const char *)text.data, "nop # ");
		CHECK(line != NULL);
		if (line != NULL) {
			end = strchr(line, '\n');
			length = end != NULL ? (size_t)(end - line) : strlen(line);
			if (length >= sizeof(statement))
				length = sizeof(statement) - 1;
			memcpy(statement, line, length);
			statement[length] = '\0';
			for (index = 0; index < sizeof(high_bytes) / sizeof(high_bytes[0]); index++) {
				found = strstr(statement, high_bytes[index]);
				CHECK(found != NULL);
			}

			CHECK(strstr(statement, "%esi") != NULL);
			CHECK(strstr(statement, "%edi") != NULL);
		}

		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	/* A Q operand after an r operand still gets a register with a byte form. */
	status = compile_to_text(&unit, q_after_r, 0, &text);
	CHECK_I64(status, 0);
	if (status == 0) {
		line = strstr((const char *)text.data, "nop # ");
		CHECK(line != NULL);
		if (line != NULL) {
			/* The statement ends with the high byte register of the Q operand. */
			found = strstr(line, "h\n");
			CHECK(found != NULL);
		}

		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	/* Guard 1: %h on esi (constraint S) is rejected. */
	status = fe_test_open(&unit, "i386", bad_esi, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_I64(fe_test_compile(&unit), 0);
		zc_buf_init(&text);
		CHECK(cg_compile(&unit.module, 0, &text, &unit.diag) != 0);
		CHECK(fe_test_diag_contains(&unit, "has no byte form"));
		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	/* Guard 2: Q with eax/ebx/ecx/edx all clobbered fails rather than picking esi/edi. */
	status = fe_test_open(&unit, "i386", bad_q_exhausted, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_I64(fe_test_compile(&unit), 0);
		zc_buf_init(&text);
		CHECK(cg_compile(&unit.module, 0, &text, &unit.diag) != 0);
		CHECK(fe_test_diag_contains(&unit, "no register is left"));
		zc_buf_free(&text);
		fe_test_close(&unit);
	}
}

static void test_q_ordering(void);

/* Checks Q/byte register prioritization across outputs, inputs, clobbers, and PIC. */
static void
test_q_ordering(void)
{
	static const char four_r_then_q[] =
		"void f(int a, int b, int c, int d, int e) {\n"
		"  __asm__ volatile(\"nop # %0 %1 %2 %3 %b4\" : \"+r\"(a), \"+r\"(b), \"+r\"(c), \"+r\"(d), \"+Q\"(e));\n"
		"}\n";
	static const char five_r_then_b[] =
		"void f(int a, int b, int c, int d, int e, int g) {\n"
		"  __asm__ volatile(\"nop # %0 %1 %2 %3 %4 %b5\" : : \"r\"(a), \"r\"(b), \"r\"(c), \"r\"(d), \"r\"(e), \"r\"(g));\n"
		"}\n";
	static const char mix_out_in[] =
		"void f(int a, int b, int c, int d, int e, int g) {\n"
		"  __asm__ volatile(\"nop # %0 %1 %2 %3 %4 %b5\" : \"+r\"(a), \"+r\"(b) : \"r\"(c), \"r\"(d), \"r\"(e), \"r\"(g));\n"
		"}\n";
	static const char clobber_too_few[] =
		"void f(int a, int b, int c, int d, int e) {\n"
		"  __asm__ volatile(\"nop\" : \"+r\"(a), \"+r\"(b), \"+r\"(c), \"+r\"(d), \"+Q\"(e) : : \"eax\", \"ecx\");\n"
		"}\n";
	static const char pic_four_r_then_q[] =
		"void f(int a, int b, int c, int d, int e) {\n"
		"  __asm__ volatile(\"nop # %0 %1 %2 %3 %b4\" : \"+r\"(a), \"+r\"(b), \"+r\"(c), \"+r\"(d), \"+Q\"(e));\n"
		"}\n";
	static const char pic_too_many_q[] =
		"void f(int a, int b, int c, int d) {\n"
		"  __asm__ volatile(\"nop\" : \"+Q\"(a), \"+Q\"(b), \"+Q\"(c), \"+Q\"(d));\n"
		"}\n";
	struct fe_test_unit unit;
	struct zc_buf text;
	int status;

	status = compile_to_text(&unit, four_r_then_q, 0, &text);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(strstr((const char *)text.data, "%esi") != NULL);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	status = compile_to_text(&unit, five_r_then_b, 0, &text);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(strstr((const char *)text.data, "%esi") != NULL);
		CHECK(strstr((const char *)text.data, "%edi") != NULL);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	status = compile_to_text(&unit, mix_out_in, 0, &text);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(strstr((const char *)text.data, "%esi") != NULL);
		CHECK(strstr((const char *)text.data, "%edi") != NULL);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	status = fe_test_open(&unit, "i386", clobber_too_few, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_I64(fe_test_compile(&unit), 0);
		zc_buf_init(&text);
		CHECK(cg_compile(&unit.module, 0, &text, &unit.diag) != 0);
		CHECK(fe_test_diag_contains(&unit, "no register is left"));
		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	status = fe_test_open(&unit, "i386", pic_four_r_then_q, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		unit.module.pic = 1;
		CHECK_I64(fe_test_compile(&unit), 0);
		zc_buf_init(&text);
		CHECK_I64(cg_compile(&unit.module, 0, &text, &unit.diag), 0);
		zc_buf_putc(&text, '\0');
		CHECK(strstr((const char *)text.data, "nop # ") != NULL);
		CHECK(strstr(strstr((const char *)text.data, "nop # "), "%ebx") == NULL);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	status = fe_test_open(&unit, "i386", pic_too_many_q, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		unit.module.pic = 1;
		CHECK_I64(fe_test_compile(&unit), 0);
		zc_buf_init(&text);
		CHECK(cg_compile(&unit.module, 0, &text, &unit.diag) != 0);
		CHECK(fe_test_diag_contains(&unit, "no register is left"));
		zc_buf_free(&text);
		fe_test_close(&unit);
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	test_template_expansion();
	test_text_of_statements();
	test_string_instructions();
	test_refusals();
	test_q_and_high_byte();
	test_q_ordering();
	return check_report("test_i386_asm");
}
