/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of inline assembly on arm64: the text a C statement becomes at
 * -O0 and -O1, its assembly by the tools, and the words the assembly makes.
 *
 * Every expectation is worked out by hand from the rules of the template and
 * of the constraint letters and from the instruction set: the first
 * allocatable general register is x9 and the first allocatable V register is
 * v16, and the word of each instruction is made from the encoding diagrams of
 * the architecture reference (the system instructions are 0xD5000000 with the
 * fields op0, op1, CRn, CRm, op2 and Rt).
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
#include "arm64/a64.h"
#include "tests/unit/fe_testlib.h"
#include "tests/a64dec.h"

/*
 * One C function, the lines the assembly must contain in order, and the words
 * the assembled object must contain.
 */
struct statement_case {
	const char *name;
	const char *source;
	const char *const *pieces;	/* NULL-terminated */
	uint32_t words[3];		/* each must be present in the code; 0 ends the list */
};

/*
 * Compiles source for arm64 and writes its assembly in text, ended by a NUL: 0, or -1 (the unit is closed).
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
	status = fe_test_open(unit, "arm64", source, 0);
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
	if (optimize != 0) {
		unit->module.passes = ir_passes_for(optimize, 0);
		ir_opt_run(&unit->module, optimize);
	}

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
 * Returns the instruction word at a word index of a section, least significant byte first.
 */
static uint32_t
word_at(
	const struct zc_obj_section *section,
	size_t index)
{
	const unsigned char *bytes;

	bytes = (const unsigned char *)section->data.data + index * 4;
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/*
 * Assembles the text and checks that every word of the list is in the code and that every word of the code decodes.
 */
static void
expect_assembles(
	const char *name,
	struct fe_test_unit *unit,
	const struct zc_buf *text,
	const uint32_t *words)
{
	struct zc_obj obj;
	const struct zc_obj_section *section;
	struct a64dec_inst decoded;
	size_t count;
	size_t index;
	unsigned number;
	int found;
	int status;

	zc_obj_init(&obj, &zc_target_arm64);
	status = as_assemble_ops("unit.s", (const char *)text->data, text->length - 1, &zc_target_arm64, &a64_as_target_ops, &obj, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  in %s: the text does not assemble\n", name);
		zc_obj_free(&obj);
		return;
	}

	section = zc_obj_section_at(&obj, zc_obj_find_section(&obj, ".text"));
	count = section->data.length / 4;

	/* Each word the hand derivation names is in the code. */
	for (number = 0;
	     number < 3 && words[number] != 0;
	     number++) {
		found = 0;
		for (index = 0;
		     index < count;
		     index++) {
			if (word_at(section, index) == words[number])
				found = 1;
		}

		CHECK(found);
		if (!found)
			printf("  in %s: no word 0x%08lX\n", name, (unsigned long)words[number]);
	}

	/* Every word of the code is an instruction the independent decoder knows. */
	for (index = 0;
	     index < count;
	     index++) {
		status = a64dec_decode(word_at(section, index), 0, &decoded);
		CHECK_I64(status, 0);
		if (status != 0)
			printf("  in %s: word %lu (0x%08lX) is not decoded\n", name, (unsigned long)index, (unsigned long)word_at(section, index));
	}

	zc_obj_free(&obj);
}

/*
 * Checks the text of C statements at -O0 and -O1: the instruction in its place, and that the text assembles to the words worked out by hand.
 *
 * Values referenced: [ARMARM] MRS (bits 31:20 are 0xD53 for op0 = 3, then op1 at 18:16, CRn at 15:12, CRm at 11:8, op2 at 7:5 and Rt at 4:0;
 * CNTVCT_EL0 is 3,3,14,0,2, CNTFRQ_EL0 is 3,3,14,0,0, TPIDR_EL0 is 3,3,13,0,2), the hints (HINT #1 is YIELD: 0xD503201F | 1 << 5), ISB (CRm 15:
 * 0xD5033FDF), DSB (0xD503309F | CRm << 8, ISH is 0b1011), SYS (DC CVAU is op1 3, CRn 7, CRm 11, op2 1: 0xD5080000 | 3 << 16 | 7 << 12 | 11 << 8 | 1 << 5;
 * IC IVAU has CRm 5), FADD (double: 0x1E602800 | Rm << 16 | Rn << 5 | Rd; single: 0x1E202800 | the same fields), ADD (immediate, 32-bit: 0x11000000 | imm12 << 10 | Rn << 5 | Rd),
 * ADD (shifted register, 64-bit: 0x8B000000 | Rm << 16 | Rn << 5 | Rd), LDR (unsigned offset, 64-bit: 0xF9400000 | imm12 << 10 | Rn << 5 | Rt, with imm12 the offset over 8), STR (the same with 0xF9000000),
 * STP and LDP of x29 and x30 at [sp] (0xA9000000 and 0xA9400000 | Rt2 << 10 | Rn << 5 | Rt), BL (0x94000000 | imm26, +4 bytes is 1) and RET (0xD65F03C0).
 */
static void
test_text_of_statements(void)
{
	static const char *const time_pieces[] = { "\tmrs x9, cntvct_el0\n", NULL };
	static const char *const frequency_pieces[] = { "\tmrs x9, cntfrq_el0\n", NULL };
	static const char *const thread_pieces[] = { "\tmrs x9, tpidr_el0\n", NULL };
	static const char *const yield_pieces[] = { "\tyield\n", NULL };
	static const char *const isb_pieces[] = { "\tisb\n", NULL };
	static const char *const dsb_pieces[] = { "\tdsb ish\n", NULL };
	static const char *const dc_pieces[] = { "\tdc cvau, x9\n", NULL };
	static const char *const ic_pieces[] = { "\tic ivau, x9\n", NULL };
	static const char *const fadd_pieces[] = { "\tfadd d16, d17, d18\n", NULL };
	static const char *const add_pieces[] = { "\tadd w9, w9, #40\n", NULL };
	static const char *const empty_pieces[] = { "\tret\n", NULL };
	static const char *const clobber_pieces[] = { "\tnop\n", NULL };
	static const char *const memory_pieces[] = { "\tldr x9, [x10]\n", NULL };
	static const char *const single_pieces[] = { "\tfadd s16, s16, s16\n", NULL };
	static const char *const single_default_pieces[] = { "\tfadd s16, s17, s18\n", NULL };
	static const char *const saved_pieces[] = { "\tstr\tx19, ", "\tstr\tx20, ", "\tadd x19, x19, x20\n", "\tldr\tx19, ", "\tldr\tx20, ", NULL };
	static const char *const link_pieces[] = { "\tstp\tx29, x30, [sp]\n", "\tbl 1f\n", "\tldp\tx29, x30, [sp]\n", NULL };
	static const struct statement_case cases[] = {
		{ "cntvct", "unsigned long f(void){unsigned long t;__asm__ volatile(\"mrs %0, cntvct_el0\":\"=r\"(t));return t;}\n", time_pieces, { 0xD53BE049U } },
		{ "cntfrq", "unsigned long f(void){unsigned long t;__asm__ volatile(\"mrs %0, cntfrq_el0\":\"=r\"(t));return t;}\n", frequency_pieces, { 0xD53BE009U } },
		{ "tpidr", "unsigned long f(void){unsigned long t;__asm__(\"mrs %0, tpidr_el0\":\"=r\"(t));return t;}\n", thread_pieces, { 0xD53BD049U } },
		{ "yield", "void f(void){__asm__ volatile(\"yield\":::\"memory\");}\n", yield_pieces, { 0xD503203FU } },
		{ "isb", "void f(void){__asm__ volatile(\"isb\":::\"memory\");}\n", isb_pieces, { 0xD5033FDFU } },
		{ "dsb", "void f(void){__asm__ volatile(\"dsb ish\":::\"memory\");}\n", dsb_pieces, { 0xD5033B9FU } },
		{ "dc cvau", "void f(void *p){__asm__ volatile(\"dc cvau, %0\"::\"r\"(p):\"memory\");}\n", dc_pieces, { 0xD50B7B29U } },
		{ "ic ivau", "void f(void *p){__asm__ volatile(\"ic ivau, %0\"::\"r\"(p):\"memory\");}\n", ic_pieces, { 0xD50B7529U } },
		{ "fadd", "double f(double a,double b){double d;__asm__(\"fadd %d0, %d1, %d2\":\"=w\"(d):\"w\"(a),\"w\"(b));return d;}\n", fadd_pieces, { 0x1E722A30U } },
		{ "add", "int f(int y){int x;__asm__(\"add %w0, %w1, #%2\":\"=r\"(x):\"0\"(y),\"i\"(40));return x;}\n", add_pieces, { 0x1100A129U } },
		{ "empty", "void f(void){__asm__ volatile(\"\":::\"memory\");}\n", empty_pieces, { 0xD65F03C0U } },
		{ "clobber", "void f(void){__asm__ volatile(\"nop\":::\"x19\",\"v8\");}\n", clobber_pieces, { 0xD503201FU } },
		{ "memory", "unsigned long f(unsigned long *p){unsigned long x;__asm__(\"ldr %0, %1\":\"=r\"(x):\"m\"(*p));return x;}\n", memory_pieces, { 0xF9400149U } },
		{ "single", "float f(float a){__asm__(\"fadd %s0, %s0, %s0\":\"+w\"(a));return a;}\n", single_pieces, { 0x1E302A10U } },
		{ "single default", "float f(float a,float b){float d;__asm__(\"fadd %0, %1, %2\":\"=w\"(d):\"w\"(a),\"w\"(b));return d;}\n", single_default_pieces, { 0x1E322A30U } },
		{ "callee saved", "unsigned long f(unsigned long a,unsigned long b){unsigned long x=a,y=b;__asm__ volatile(\"add %0, %0, %1\":\"+r\"(x),\"+r\"(y)::\"x0\",\"x1\",\"x2\",\"x3\",\"x4\",\"x5\",\"x6\",\"x7\",\"x8\",\"x9\",\"x10\",\"x11\",\"x12\",\"x13\",\"x14\");return x+y;}\n", saved_pieces, { 0x8B140273U, 0xF9000BB3U, 0xF9400BB3U } },
		{ "link register", "void f(void){__asm__ volatile(\"bl 1f\\n1:\":::\"lr\");}\n", link_pieces, { 0x94000001U, 0xA9007BFDU, 0xA9407BFDU } }
	};
	struct fe_test_unit unit;
	struct zc_buf text;
	unsigned number;
	int optimize;
	int status;

	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++) {
		for (optimize = 0;
		     optimize <= 1;
		     optimize++) {
			status = compile_to_text(&unit, cases[number].source, optimize, &text);
			if (status != 0)
				continue;

			expect_in_order(cases[number].name, (const char *)text.data, cases[number].pieces);
			expect_assembles(cases[number].name, &unit, &text, cases[number].words);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}
	}
}

/*
 * Checks that an empty statement writes no line of its own.
 */
static void
test_empty_statement_writes_nothing(void)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	int optimize;
	int status;

	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		status = compile_to_text(&unit, "void f(void){__asm__ volatile(\"\":::\"memory\");}\n", optimize, &text);
		if (status != 0)
			continue;

		/* The only blank-looking line a statement could write is a tab and a newline. */
		CHECK(strstr((const char *)text.data, "\t\n") == NULL);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}
}

/*
 * Checks that a callee-saved register named as a clobber is saved and restored by the function: the save before the statement and the load after it.
 *
 * Values referenced: [AAPCS64] 2026Q3, "General-purpose Registers" (x19 to x28 are callee-saved) and "SIMD and Floating-Point Registers" (the low 64 bits of v8 to v15
 * are callee-saved), so a function that destroys them keeps their values for the caller.
 */
static void
test_clobber_is_saved(void)
{
	static const char *const pieces[] = { "\tstr\tx19, ", "\tstr\td8, ", "\tnop\n", "\tldr\tx19, ", "\tldr\td8, ", NULL };
	struct fe_test_unit unit;
	struct zc_buf text;
	int optimize;
	int status;

	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		status = compile_to_text(&unit, "void f(void){__asm__ volatile(\"nop\":::\"x19\",\"v8\");}\n", optimize, &text);
		if (status != 0)
			continue;

		expect_in_order("save of x19 and v8", (const char *)text.data, pieces);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}
}

/*
 * Checks the refusals of the front end that are specific to arm64: a letter of another target, an unknown register name, a reserved register in the clobbers
 * and a modifier that has no meaning.
 */
static void
test_refusals(void)
{
	static const struct {
		const char *source;
		const char *message;
	} cases[] = {
		{ "int f(int x){__asm__(\"nop\"::\"f\"(x));return x;}\n", "unsupported asm constraint 'f'" },
		{ "int f(int x){__asm__(\"nop\"::\"x\"(x));return x;}\n", "unsupported asm constraint 'x'" },
		{ "void f(void){__asm__ volatile(\"nop\":::\"rax\");}\n", "unknown asm clobber 'rax'" },
		{ "void f(void){__asm__ volatile(\"nop\":::\"sp\");}\n", "the asm clobber 'sp' is the stack pointer or the frame pointer" },
		{ "void f(void){__asm__ volatile(\"nop\":::\"x18\");}\n", "the asm clobber 'x18' is a register the compiler reserves" },
		{ "double f(double x){__asm__(\"nop %w0\":\"=w\"(x));return x;}\n", "the asm operand modifier 'w' does not fit operand 0" },
		{ "int f(int x){__asm__(\"nop %d0\":\"=r\"(x));return x;}\n", "the asm operand modifier 'd' does not fit operand 0" },
		{ "int f(int x){__asm__(\"nop %e0\":\"=r\"(x));return x;}\n", "unsupported asm operand modifier 'e'" }
	};
	struct fe_test_unit unit;
	unsigned number;
	int status;

	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++) {
		status = fe_test_open(&unit, "arm64", cases[number].source, 0);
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
 * Checks C-level optimization effects at -O1 vs -O2 with test-branch and indexed addressing.
 */
static void
test_opt_branches_and_indexing(void)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	int status;
	static const char src_cbz[] = "int f(int *p) { if (p) return *p; return 0; }\n";
	static const char src_idx[] = "int f(int *p, int i) { return p[i]; }\n";

	/* Without -O2 passes, if (p) does not use cbz and p[i] does not use sxtw indexing. */
	status = compile_to_text(&unit, src_cbz, 1, &text);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(strstr((const char *)text.data, "\tcbz\t") == NULL);
		CHECK(strstr((const char *)text.data, "\tcbnz\t") == NULL);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	/* With test-branch enabled, if (p) emits cbz. */
	status = fe_test_open(&unit, "arm64", src_cbz, 0);
	CHECK_I64(status, 0);
	if (status == 0 && fe_test_compile(&unit) == 0) {
		unit.module.passes = ir_passes_for(2, 0) | IR_PASS_TEST_BRANCH;
		ir_opt_run(&unit.module, 2);
		zc_buf_init(&text);
		CHECK_I64(cg_compile(&unit.module, 1, &text, &unit.diag), 0);
		zc_buf_putc(&text, 0);
		CHECK(strstr((const char *)text.data, "\tcbz\t") != NULL || strstr((const char *)text.data, "\tcbnz\t") != NULL);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	/* p[i] at -O1 does not emit sxtw #2; at -O2 it emits ldr w0, [x0, w1, sxtw #2]. */
	status = compile_to_text(&unit, src_idx, 1, &text);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(strstr((const char *)text.data, "sxtw #2") == NULL);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}

	status = compile_to_text(&unit, src_idx, 2, &text);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(strstr((const char *)text.data, "\tldr\tw") != NULL);
		CHECK(strstr((const char *)text.data, ", sxtw #2]") != NULL);
		if (strstr((const char *)text.data, ", sxtw #2]") == NULL)
			printf("  actual p[i] asm:\n%s\n", (const char *)text.data);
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
	test_text_of_statements();
	test_empty_statement_writes_nothing();
	test_clobber_is_saved();
	test_refusals();
	test_opt_branches_and_indexing();
	return check_report("test_a64_asm");
}
