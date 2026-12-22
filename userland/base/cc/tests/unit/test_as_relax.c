/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the assembler's passes: instructions with a short and a long
 * form (the toy target's t.br and t.imm) whose forms the core chooses after
 * the layout is known.
 *
 * The toy branch is 0xB0 and a signed byte, or 0xB1 and a 32-bit field; the
 * toy immediate is 0xB2 and a byte, or 0xB3 and a 32-bit field.  Every
 * distance below is worked out by hand from the lengths 2 and 5.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"

/* The relocation numbers of the toy target that these tests look for. */
#define TOY_RELOC_ABS32		101U
#define TOY_RELOC_REL32		102U

/*
 * One assembly run: the object it built, the diagnostics it wrote to a
 * stream the test can read back, and the status as_assemble_ops returned.
 */
struct run {
	struct zc_obj obj;
	struct zc_diag diag;
	FILE *stream;
	int status;
};

/* Assembles text with an operation table into result. */
static void
run_with(
	struct run *result,
	const struct as_target_ops *ops,
	const char *text)
{
	/* Starts diagnostics that write to a stream the test reads back. */
	result->stream = tmpfile();
	zc_diag_init(&result->diag, "as", result->stream);

	/* Assembles the text into a fresh object. */
	zc_obj_init(&result->obj, ops->target);
	result->status = as_assemble_ops("t.s", text, strlen(text), ops->target, ops, &result->obj, &result->diag);
}

/* Assembles text with the toy target that has passes. */
static void
run_relax(
	struct run *result,
	const char *text)
{
	run_with(result, &as_toy_relax_ops, text);
}

/* Frees what a run holds. */
static void
run_free(
	struct run *result)
{
	zc_obj_free(&result->obj);
	fclose(result->stream);
}

/* Counts how many times the diagnostics of a run contain the text. */
static int
run_said_times(
	struct run *result,
	const char *needle)
{
	char buffer[8192];
	size_t count;
	const char *found;
	int times;

	/* Reads back everything written so far. */
	fflush(result->stream);
	rewind(result->stream);
	count = fread(buffer, 1, sizeof(buffer) - 1, result->stream);
	buffer[count] = '\0';
	fseek(result->stream, 0, SEEK_END);

	/* Counts the places the text is found. */
	times = 0;
	found = strstr(buffer, needle);
	while (found != NULL) {
		times++;
		found = strstr(found + 1, needle);
	}

	/* Succeeded: the number of times. */
	return times;
}

/* Returns the section called name, or NULL. */
static const struct zc_obj_section *
run_section(
	struct run *result,
	const char *name)
{
	uint32_t index;

	index = zc_obj_find_section(&result->obj, name);
	if (index == ZC_OBJ_NONE)
		return NULL;

	/* Succeeded: the section. */
	return zc_obj_section_at(&result->obj, index);
}

/* Checks that the first count bytes of a section of a finished run are the expected ones, and that the section is total bytes long. */
static void
expect_head(
	struct run *result,
	const char *name,
	const unsigned char *expected,
	size_t count,
	size_t total)
{
	const struct zc_obj_section *section;

	section = run_section(result, name);
	CHECK(section != NULL);
	if (section == NULL)
		return;
	CHECK_U64(section->data.length, total);
	if (section->data.length >= count)
		CHECK_MEM(section->data.data, expected, count);
}

/* Assembles text with the passes and checks the start and the length of .text. */
static void
expect_relax_head(
	const char *source,
	const unsigned char *expected,
	size_t count,
	size_t total)
{
	struct run result;

	run_relax(&result, source);
	CHECK_I64(result.status, 0);
	expect_head(&result, ".text", expected, count, total);
	run_free(&result);
}

/* Checks relax branch forward. */
static void
test_relax_branch_forward(void)
{
	static const unsigned char short_edge[] = { 0xb0, 0x7e };
	static const unsigned char short_last[] = { 0xb0, 0x7f };
	static const unsigned char long_first[] = { 0xb1, 0x80, 0x00, 0x00, 0x00 };
	static const unsigned char to_next[] = { 0xb0, 0x00 };

	/* The distance is counted from the end of the short form, which is two bytes: 126 and 127 reach, and 128 does not. */
	expect_relax_head(".text\nt.br L\n.space 126\nL:\n", short_edge, 2, 128);
	expect_relax_head(".text\nt.br L\n.space 127\nL:\n", short_last, 2, 129);

	/* The long form is five bytes, and the label is then 133 bytes in; the field counts from the end of the five. */
	expect_relax_head(".text\nt.br L\n.space 128\nL:\n", long_first, 5, 133);

	/* A label at the very next byte is distance 0. */
	expect_relax_head(".text\nt.br L\nL:\n", to_next, 2, 2);

	/* A local label of the assembler's own kind is as good as any. */
	expect_relax_head(".text\nt.br .Lnear\n.Lnear:\n", to_next, 2, 2);

	/* A numeric label too, forward and backward. */
	expect_relax_head(".text\nt.br 1f\n1:\n", to_next, 2, 2);
}

/* Checks relax branch backward. */
static void
test_relax_branch_backward(void)
{
	static const unsigned char reach[] = { 0xb0, 0x80 };
	static const unsigned char beyond[] = { 0xb1, 0x7c, 0xff, 0xff, 0xff };
	struct run result;
	const struct zc_obj_section *text;

	/* A branch at offset 126 ends at 128, so the start of the section is 128 bytes behind: the last distance that reaches. */
	run_relax(&result, ".text\nL:\n.space 126\nt.br L\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, 128);
		CHECK_MEM(text->data.data + 126, reach, 2);
	}
	run_free(&result);

	/* One byte further it is long: the branch at 127 ends at 132, and the field is -132, which is 0xffffff7c. */
	run_relax(&result, ".text\nL:\n.space 127\nt.br L\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, 132);
		CHECK_MEM(text->data.data + 127, beyond, 5);
	}
	run_free(&result);
}

/* Checks relax cascade: one branch made long makes another that spans it long. */
static void
test_relax_cascade(void)
{
	/*
	 * Branch A is at offset 0 and goes to Lc; branch B is 124 bytes after it and goes back to L0.
	 * With both short, A reaches 128 bytes ahead of its end (too far) and B reaches 128 bytes behind its end (just enough).
	 * A becomes long first; that moves B 3 bytes further from L0, so B becomes long in the next pass.
	 * A (5 bytes) is followed by 124 zero bytes, B at 129 (5 bytes) and 2 zero bytes; Lc is at 136.
	 * A's field is 136 - 5 = 131 = 0x83, B's field is 0 - (129 + 5) = -134 = 0xffffff7a.
	 */
	static const unsigned char branch_a[] = { 0xb1, 0x83, 0x00, 0x00, 0x00 };
	static const unsigned char branch_b[] = { 0xb1, 0x7a, 0xff, 0xff, 0xff };
	struct run result;
	const struct zc_obj_section *text;

	run_relax(&result, ".text\nL0:\nt.br Lc\n.space 124\nt.br L0\n.space 2\nLc:\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, 136);
		CHECK_MEM(text->data.data, branch_a, 5);
		CHECK_MEM(text->data.data + 129, branch_b, 5);
	}
	run_free(&result);
}

/* Checks relax align: growth absorbed by padding that the CPU's own padding routine writes. */
static void
test_relax_align(void)
{
	static const unsigned char head[] = { 0xb1, 0x83, 0x00, 0x00, 0x00 };
	static const unsigned char padding[] = { 0xdd, 0xdd, 0xdd, 0xdd };
	struct run result;
	const struct zc_obj_section *text;

	/*
	 * Short, the branch ends at 2 and the label is at 136 (127 bytes and then padding up to a multiple of 8): 134 away, too far.
	 * Long, the five bytes and 127 more make 132, and the padding is 4 bytes to the same 136: the label did not move.
	 * The field is 136 - 5 = 131 = 0x83, and the padding is the 0xdd of the table's own routine.
	 */
	run_relax(&result, ".text\nt.br L\n.space 127\n.balign 8\nL:\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, 136);
		CHECK_MEM(text->data.data, head, 5);
		CHECK_MEM(text->data.data + 132, padding, 4);
	}
	run_free(&result);

	/* Without passes the padding comes from the plain routine. */
	run_with(&result, &as_toy_ops, ".text\nt.nop\n.balign 4\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, 4);
		CHECK_U64(text->data.data[1], 0xcc);
	}
	run_free(&result);
}

/* Checks relax which targets are short. */
static void
test_relax_targets(void)
{
	static const unsigned char near_form[] = { 0xb0, 0x00 };
	static const unsigned char far_form[] = { 0xb1, 0x00, 0x00, 0x00, 0x00 };
	struct run result;
	const struct zc_obj_section *text;
	const struct zc_obj_reloc *reloc;

	/* A label of the same section that cannot be replaced is short; a global one is long, even when .globl comes after the branch. */
	expect_relax_head(".text\n.local l\nt.br l\nl:\n", near_form, 2, 2);
	expect_relax_head(".text\nt.br g\n.globl g\ng:\n", far_form, 5, 5);
	expect_relax_head(".text\n.globl g\nt.br g\ng:\n", far_form, 5, 5);
	expect_relax_head(".text\n.weak w\nt.br w\nw:\n", far_form, 5, 5);

	/* A name set to a label stands for it. */
	expect_relax_head(".text\n.set alias, l\nt.br alias\nl:\n", near_form, 2, 2);

	/* A long branch to a global label is a relocation against it: the field counts from the end of the five bytes, so the addend is -4. */
	run_relax(&result, ".text\nt.br g\n.globl g\ng:\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->relocs.count, 1);
		if (text->relocs.count == 1) {
			reloc = zc_vec_at(&text->relocs, 0);
			CHECK_U64(reloc->offset, 1);
			CHECK_U64(reloc->type, TOY_RELOC_REL32);
			CHECK_I64(reloc->addend, -4);
		}
	}
	run_free(&result);

	/* An undefined name and a label of another section are long, with a relocation. */
	run_relax(&result, ".text\nt.br ext\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, 5);
		CHECK_U64(text->data.data[0], 0xb1);
		CHECK_U64(text->relocs.count, 1);
	}
	run_free(&result);
	run_relax(&result, ".text\nt.br d\n.data\nd: .byte 0\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, 5);
		CHECK_U64(text->data.data[0], 0xb1);
		CHECK_U64(text->relocs.count, 1);
	}
	run_free(&result);
}

/* Checks relax immediate. */
static void
test_relax_immediate(void)
{
	static const unsigned char small[] = { 0xb2, 0x64 };
	static const unsigned char lowest[] = { 0xb2, 0x80 };
	static const unsigned char highest[] = { 0xb2, 0x7f };
	static const unsigned char above[] = { 0xb3, 0x80, 0x00, 0x00, 0x00 };
	static const unsigned char below[] = { 0xb3, 0x7f, 0xff, 0xff, 0xff };
	static const unsigned char forward_small[] = { 0xb2, 0x01, 0x00 };
	static const unsigned char forward_big[] = { 0xb3, 0xc8, 0x00, 0x00, 0x00 };
	static const unsigned char itself_short[] = { 0xb2, 0x7f };
	static const unsigned char itself_long[] = { 0xb3, 0x83, 0x00, 0x00, 0x00 };
	static const unsigned char followed[] = { 0xb1, 0xca, 0x00, 0x00, 0x00, 0xb2, 0x05 };
	struct run result;
	const struct zc_obj_section *text;
	const struct zc_obj_reloc *reloc;

	/* A constant that fits a signed byte is the short form. */
	expect_relax_head(".text\nt.imm 100\n", small, 2, 2);
	expect_relax_head(".text\nt.imm -128\n", lowest, 2, 2);
	expect_relax_head(".text\nt.imm 127\n", highest, 2, 2);

	/* One more either way is the long form. */
	expect_relax_head(".text\nt.imm 128\n", above, 5, 5);
	expect_relax_head(".text\nt.imm -129\n", below, 5, 5);

	/* A value known only at the end counts too: the distance of two labels that are both ahead. */
	expect_relax_head(".text\nt.imm L-M\nM: .byte 0\nL:\n", forward_small, 3, 3);
	run_relax(&result, ".text\nt.imm L-M\nM:\n.space 200\nL:\n");
	CHECK_I64(result.status, 0);
	expect_head(&result, ".text", forward_big, 5, 205);
	run_free(&result);

	/* A distance that includes the instruction itself: with the two bytes of the short form it is 127, and with the five of the long one 131. */
	expect_relax_head(".text\nS:\nt.imm L-S\n.space 125\nL:\n", itself_short, 2, 127);
	run_relax(&result, ".text\nS:\nt.imm L-S\n.space 126\nL:\n");
	CHECK_I64(result.status, 0);
	expect_head(&result, ".text", itself_long, 5, 131);
	run_free(&result);

	/* A distance between labels that is read at once follows the layout of the instructions before it: a branch made long makes it 5 instead of 2. */
	run_relax(&result, ".text\nS:\nt.br T\nE:\nt.imm E-S\n.space 200\nT:\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, 207);
		CHECK_MEM(text->data.data, followed, sizeof(followed));
	}
	run_free(&result);

	/* A name that is not known is long, with a relocation. */
	run_relax(&result, ".text\nt.imm ext\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, 5);
		CHECK_U64(text->data.data[0], 0xb3);
		CHECK_U64(text->relocs.count, 1);
		if (text->relocs.count == 1) {
			reloc = zc_vec_at(&text->relocs, 0);
			CHECK_U64(reloc->type, TOY_RELOC_ABS32);
		}
	}
	run_free(&result);
}

/* Checks relax org: a location fixed by .org is not moved by the forms before it. */
static void
test_relax_org(void)
{
	static const unsigned char head[] = { 0xb1, 0xc3, 0x00, 0x00, 0x00 };
	struct run result;

	/* The branch reaches a label at 200, which is far for the short form; the five bytes of the long form leave 195 for the gap. */
	run_relax(&result, ".text\nt.br L\n.org 200\nL:\n");
	CHECK_I64(result.status, 0);
	expect_head(&result, ".text", head, 5, 200);
	run_free(&result);

	/* A .org that the long form no longer fits before is an error, said once: the short form fits (2 + 196 = 198), the long one does not. */
	run_relax(&result, ".text\nt.br L\n.space 196\n.org 198\nL:\n");
	CHECK_I64(result.status, -1);
	CHECK_I64(run_said_times(&result, "cannot move backwards"), 1);
	CHECK_U64(result.diag.error_count, 1);
	run_free(&result);
}

/* Checks relax errors that appear only in a longer layout. */
static void
test_relax_late_errors(void)
{
	static const unsigned char immediate[] = { 0xb2, 0x00 };
	struct run result;
	const struct zc_obj_section *text;

	/*
	 * The division is by 3 while the first branch is short, and by 0 once it is long: the immediate asks for no item in that pass,
	 * and the branch after it is met where the immediate was.  The error is the real pass's, said once, and nothing aborts.
	 */
	run_relax(&result, ".text\nc: t.br far\nd:\nt.imm 1/((c-d)+5)\nt.br c\n.space 200\nfar: t.nop\n");
	CHECK_I64(result.status, -1);
	CHECK_I64(run_said_times(&result, "division by zero"), 1);
	CHECK_U64(result.diag.error_count, 1);
	run_free(&result);

	/*
	 * The same shape the other way: the division is by 0 while both branches are short and by 3 once the first is long.
	 * The immediate is not asked for in the first pass, so the second branch takes the number the immediate has later; that branch must not be made long
	 * in its place.  The immediate is 1/3 = 0, which is short: 0xb2 0x00, after the five bytes of the first branch.
	 */
	run_relax(&result, ".text\na: t.br far\nb:\nt.imm 1/((b-a)-2)\nt.br far\n.space 200\nfar: t.nop\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, 5 + 2 + 5 + 200 + 1);
		CHECK_MEM(text->data.data + 5, immediate, 2);
	}
	run_free(&result);
}

/* Checks relax diagnostics: an error is said once, by the real pass, however many passes there were. */
static void
test_relax_diagnostics(void)
{
	struct run result;

	/* An unknown instruction before any branch. */
	run_relax(&result, ".text\nbogus\nt.nop\n");
	CHECK_I64(result.status, -1);
	CHECK_I64(run_said_times(&result, "unknown instruction"), 1);
	CHECK_U64(result.diag.error_count, 1);
	run_free(&result);

	/* One in a text that needs a second pass, and a second one after it. */
	run_relax(&result, ".text\nt.br L\n.space 130\nbogus\nL:\nbogus2\n");
	CHECK_I64(result.status, -1);
	CHECK_I64(run_said_times(&result, "unknown instruction"), 2);
	CHECK_U64(result.diag.error_count, 2);
	run_free(&result);

	/* A branch to a label that never comes: the error is of the end of the assembly, said once. */
	run_relax(&result, ".text\nt.br .Lmissing\n");
	CHECK_I64(result.status, -1);
	CHECK_I64(run_said_times(&result, "undefined local label"), 1);
	run_free(&result);

	/* A warning of the real pass is written once, and counted once. */
	run_relax(&result, ".text\nt.br L\n.space 130\nL:\n.pushsection .data\n");
	CHECK_I64(result.status, 0);
	CHECK_I64(run_said_times(&result, "unbalanced .pushsection"), 1);
	CHECK_U64(result.diag.warning_count, 1);
	run_free(&result);

	/* Without passes the same instructions are not instructions at all. */
	run_with(&result, &as_toy_ops, ".text\nt.br L\nL:\n");
	CHECK_I64(result.status, -1);
	CHECK_I64(run_said_times(&result, "unknown instruction"), 1);
	run_free(&result);
}

/* Checks relax plain: a table without passes assembles as it always did, in one pass. */
static void
test_relax_plain(void)
{
	static const unsigned char expected[] = { 0, 0xcc, 0xcc, 0xcc, 4, 0, 0 };
	struct run result;

	run_with(&result, &as_toy_ops, ".text\nt.nop\n.balign 4\nt.abs8 4\n.zero 2\n");
	CHECK_I64(result.status, 0);
	expect_head(&result, ".text", expected, sizeof(expected), 7);
	run_free(&result);

	/* The tables without passes have no may_relax, and the table with passes has. */
	CHECK_I64(as_toy_ops.may_relax, 0);
	CHECK(as_toy_ops.fill_code_at == NULL);
	CHECK_I64(as_toy_relax_ops.may_relax, 1);
	CHECK(as_toy_relax_ops.fill_code_at != NULL);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_relax_branch_forward();
	test_relax_branch_backward();
	test_relax_cascade();
	test_relax_align();
	test_relax_targets();
	test_relax_immediate();
	test_relax_org();
	test_relax_late_errors();
	test_relax_diagnostics();
	test_relax_plain();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_relax");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
