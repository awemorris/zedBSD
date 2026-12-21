/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of inline assembly on riscv64: the text a C statement becomes at
 * -O0 and -O1, its assembly by the tools, and the words the assembly makes.
 *
 * Every expectation is worked out by hand from the rules of the template and
 * of the constraint letters and from the instruction set: the register the
 * first allocatable general register is (t0), and the word of each
 * instruction from the listings of the manual (the CSR instructions are
 * SYSTEM, funct3 010 for csrrs; the counters are the numbers 0xC00 and
 * 0xC01).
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
#include "riscv64/rv.h"
#include "tests/unit/fe_testlib.h"
#include "tests/rvdec.h"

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
 * Compiles source for riscv64 and writes its assembly in text, ended by a NUL: 0, or -1 (the unit is closed).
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
	status = fe_test_open(unit, "riscv64", source, 0);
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
	struct rvdec_inst decoded;
	size_t count;
	size_t index;
	unsigned number;
	int found;
	int status;

	zc_obj_init(&obj, &zc_target_riscv64);
	status = as_assemble_ops("unit.s", (const char *)text->data, text->length - 1, &zc_target_riscv64, &rv_as_target_ops, &obj, &unit->diag);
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
		status = rvdec_decode(word_at(section, index), &decoded);
		CHECK_I64(status, 0);
		if (status != 0)
			printf("  in %s: word %lu (0x%08lX) is not decoded\n", name, (unsigned long)index, (unsigned long)word_at(section, index));
	}

	zc_obj_free(&obj);
}

/*
 * Checks the text of C statements at -O0 and -O1: the instruction in its place, and that the text assembles to the words worked out by hand.
 *
 * Values referenced: [RVISA] Zicsr (csrrs rd, csr, x0: bits 31:20 the CSR, 19:15 rs1, 14:12 010, 11:7 rd, 6:0 1110011; time is 0xC01, cycle
 * 0xC00), Zifencei (fence.i is 0x0000100F), Zihintpause (pause is fence with pred w and succ 0: 0x0100000F), the ABI register t0 is x5 and
 * tp is x4, and mv rd, rs is addi rd, rs, 0.
 */
static void
test_text_of_statements(void)
{
	static const char *const time_pieces[] = { "\trdtime t0\n", NULL };
	static const char *const cycle_pieces[] = { "\tcsrr t0, cycle\n", NULL };
	static const char *const tp_pieces[] = { "\tmv t0, tp\n", NULL };
	static const char *const pause_pieces[] = { "\tpause\n", NULL };
	static const char *const fencei_pieces[] = { "\tfence.i\n", NULL };
	static const char *const empty_pieces[] = { "\tret\n", NULL };
	static const char *const add_pieces[] = { "\taddiw t0, t0, 40\n", NULL };
	static const char *const clobber_pieces[] = { "\tnop\n", NULL };
	static const struct statement_case cases[] = {
		{ "rdtime", "unsigned long f(void){unsigned long t;__asm__ volatile(\"rdtime %0\":\"=r\"(t));return t;}\n", time_pieces, { 0xC01022F3U } },
		{ "csrr", "unsigned long f(void){unsigned long t;__asm__ volatile(\"csrr %0, cycle\":\"=r\"(t));return t;}\n", cycle_pieces, { 0xC00022F3U } },
		{ "mv tp", "unsigned long f(void){unsigned long t;__asm__(\"mv %0, tp\":\"=r\"(t));return t;}\n", tp_pieces, { 0x00020293U } },
		{ "pause", "void f(void){__asm__ volatile(\"pause\":::\"memory\");}\n", pause_pieces, { 0x0100000FU } },
		{ "fence.i", "void f(void){__asm__ volatile(\"fence.i\":::\"memory\");}\n", fencei_pieces, { 0x0000100FU } },
		{ "empty", "void f(void){__asm__ volatile(\"\":::\"memory\");}\n", empty_pieces, { 0x00008067U } },
		{ "addiw", "int f(int x){__asm__(\"addiw %0, %0, %c1\":\"+r\"(x):\"i\"(40));return x;}\n", add_pieces, { 0x0282829BU } },
		{ "clobber", "void f(void){__asm__ volatile(\"nop\":::\"s1\",\"fs0\");}\n", clobber_pieces, { 0x00000013U } }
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
 * Checks that a callee-saved register named as a clobber is saved and restored by the function: the save before the statement and the load after it.
 *
 * Values referenced: the standard calling convention: s1 (x9) is callee-saved, so a function that destroys it keeps its value for the caller.
 */
static void
test_clobber_is_saved(void)
{
	static const char *const pieces[] = { "\tsd\ts1, ", "\tnop\n", "\tld\ts1, ", NULL };
	struct fe_test_unit unit;
	struct zc_buf text;
	int optimize;
	int status;

	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		status = compile_to_text(&unit, "void f(void){__asm__ volatile(\"nop\":::\"s1\");}\n", optimize, &text);
		if (status != 0)
			continue;

		expect_in_order("save of s1", (const char *)text.data, pieces);
		zc_buf_free(&text);
		fe_test_close(&unit);
	}
}

/*
 * Checks the refusals of the front end that are specific to riscv64: a letter of another target, an unknown register name and a stack register in the clobbers.
 */
static void
test_refusals(void)
{
	static const struct {
		const char *source;
		const char *message;
	} cases[] = {
		{ "int f(int x){__asm__(\"nop\"::\"a\"(x));return x;}\n", "unsupported asm constraint 'a'" },
		{ "int f(int x){__asm__(\"nop\"::\"x\"(x));return x;}\n", "unsupported asm constraint 'x'" },
		{ "void f(void){__asm__ volatile(\"nop\":::\"rax\");}\n", "unknown asm clobber 'rax'" },
		{ "void f(void){__asm__ volatile(\"nop\":::\"sp\");}\n", "the asm clobber 'sp' is the stack pointer or the frame pointer" },
		{ "void f(void){__asm__ volatile(\"nop\":::\"tp\");}\n", "the asm clobber 'tp' is a register the compiler reserves" },
		{ "int f(int x){__asm__(\"nop %w0\":\"=r\"(x));return x;}\n", "unsupported asm operand modifier 'w'" }
	};
	struct fe_test_unit unit;
	unsigned number;
	int status;

	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++) {
		status = fe_test_open(&unit, "riscv64", cases[number].source, 0);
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
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	test_text_of_statements();
	test_clobber_is_saved();
	test_refusals();
	return check_report("test_rv_asm");
}
