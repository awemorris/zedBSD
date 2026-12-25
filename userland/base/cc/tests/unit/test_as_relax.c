/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the assembler's passes: instructions with a short and a long
 * form (the toy target's t.br and t.imm, and the x86_64 jumps) whose forms
 * the core chooses after the layout is known.
 *
 * The toy branch is 0xB0 and a signed byte, or 0xB1 and a 32-bit field; the
 * toy immediate is 0xB2 and a byte, or 0xB3 and a 32-bit field.  Every
 * distance below is worked out by hand from the lengths 2 and 5.
 *
 * The x86_64 jmp is EB and a signed byte, or E9 and a 32-bit field; a
 * conditional jump (je is 74, jne 75) is 7x and a signed byte, or 0F 8x and
 * a 32-bit field; call is E8 and a 32-bit field only (Intel SDM Vol. 2,
 * JMP, Jcc, CALL).  The distances are worked out from the lengths 2, 5 and
 * 6.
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
 * Counts the instructions the passes read, so that a test can tell how many
 * passes an assembly took.
 */
static unsigned long x64_instructions;

/* Reads one x86_64 instruction and counts it. */
static int
counting_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	const struct as_target_ops *ops;
	int status;

	x64_instructions++;
	ops = as_target_ops_for(ZC_ARCH_X86_64);
	status = ops->instruction(ctx, mnemonic, lex);

	/* Succeeded or failed as the x86_64 encoder did. */
	return status;
}

/* Assembles text with the x86_64 assembler, which has passes. */
static void
run_x64(
	struct run *result,
	const char *text)
{
	run_with(result, as_target_ops_for(ZC_ARCH_X86_64), text);
}

/* Checks the first bytes and the length of one section of an x86_64 assembly. */
static void
expect_x64(
	const char *source,
	const unsigned char *expected,
	size_t count,
	size_t total)
{
	struct run result;

	run_x64(&result, source);
	CHECK_I64(result.status, 0);
	expect_head(&result, ".text", expected, count, total);
	run_free(&result);
}

/* Checks the bytes at offset in .text of a finished run. */
static void
expect_at(
	struct run *result,
	size_t offset,
	const unsigned char *expected,
	size_t count)
{
	const struct zc_obj_section *section;

	section = run_section(result, ".text");
	CHECK(section != NULL);
	if (section == NULL)
		return;
	CHECK(section->data.length >= offset + count);
	if (section->data.length >= offset + count)
		CHECK_MEM(section->data.data + offset, expected, count);
}

/* Checks x86_64 jumps: the edges of the signed byte, forward and backward. */
static void
test_x64_edges(void)
{
	static const unsigned char forward_last[] = { 0xeb, 0x7f };
	static const unsigned char forward_over[] = { 0xe9, 0x80, 0x00, 0x00, 0x00 };
	static const unsigned char back_last[] = { 0xeb, 0x80 };
	static const unsigned char back_over[] = { 0xe9, 0x7c, 0xff, 0xff, 0xff };
	static const unsigned char equal_last[] = { 0x74, 0x7f };
	static const unsigned char unequal_over[] = { 0x0f, 0x85, 0x80, 0x00, 0x00, 0x00 };
	struct run result;

	/* 127 bytes after the short form reach; 128 do not. */
	expect_x64(".text\njmp L\n.space 127\nL:\n", forward_last, 2, 129);
	expect_x64(".text\njmp L\n.space 128\nL:\n", forward_over, 5, 133);

	/* A jump at 126 ends at 128, 128 bytes after the start; one at 127 is out of reach. */
	run_x64(&result, ".text\nL:\n.space 126\njmp L\n");
	CHECK_I64(result.status, 0);
	expect_at(&result, 126, back_last, 2);
	run_free(&result);
	run_x64(&result, ".text\nL:\n.space 127\njmp L\n");
	CHECK_I64(result.status, 0);
	expect_at(&result, 127, back_over, 5);
	run_free(&result);

	/* The conditional jumps have the same edges, and a near form of six bytes. */
	expect_x64(".text\nje L\n.space 127\nL:\n", equal_last, 2, 129);
	expect_x64(".text\njne L\n.space 128\nL:\n", unequal_over, 6, 134);
}

/* Checks that a jump made long pushes the jumps around it out of reach, in as few passes as the layout allows. */
static void
test_x64_chain(void)
{
	static const unsigned char first[] = { 0xe9, 0x81, 0x00, 0x00, 0x00 };
	static const unsigned char second[] = { 0xe9, 0xc8, 0x00, 0x00, 0x00 };
	static const unsigned char ahead[] = { 0xe9, 0x47, 0x01, 0x00, 0x00 };
	static const unsigned char behind[] = { 0xe9, 0x7c, 0xff, 0xff, 0xff };
	struct as_target_ops counting;
	struct run result;

	counting = *as_target_ops_for(ZC_ARCH_X86_64);
	counting.instruction = counting_instruction;

	/*
	 * The first jump reaches L1 only while the second is short (126 bytes),
	 * and the second does not reach L2: both are long (129 and 200 bytes).
	 * The check after the first pass sees both, so two passes are enough.
	 */
	x64_instructions = 0;
	run_with(&result, &counting, ".text\njmp L1\n.space 124\njmp L2\nL1:\n.space 200\nL2:\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(x64_instructions, 4);
	expect_at(&result, 0, first, 5);
	expect_at(&result, 129, second, 5);
	CHECK_U64(run_section(&result, ".text")->data.length, 334);
	run_free(&result);

	/* A jump back over one that is made long counts its growth too: L0 is 129 bytes behind the end of the short form. */
	x64_instructions = 0;
	run_with(&result, &counting, ".text\nL0:\njmp L9\n.space 122\njmp L0\n.space 200\nL9:\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(x64_instructions, 4);
	expect_at(&result, 0, ahead, 5);
	expect_at(&result, 127, behind, 5);
	CHECK_U64(run_section(&result, ".text")->data.length, 332);
	run_free(&result);
}

/*
 * Checks the edge of the rel8 range after growth: a jump made long between a
 * branch and its target can leave the distance at 127 or push it to 128, and
 * one that begins at the target does not count.
 */
static void
test_x64_stretched_edges(void)
{
	static const unsigned char reaches[] = { 0xeb, 0x7f };
	static const unsigned char too_far[] = { 0xe9, 0x80, 0x00, 0x00, 0x00 };
	static const unsigned char far_after_reaches[] = { 0xe9, 0x42, 0x01, 0x00, 0x00 };
	static const unsigned char at_target[] = { 0xe9, 0xc8, 0x00, 0x00, 0x00 };
	struct as_target_ops counting;
	struct run result;

	/* The jump inside grows from 2 to 5 bytes, taking the distance from 124 to 127: the outer one stays short. */
	run_x64(&result, ".text\njmp L1\njmp F\n.space 122\nL1:\n.space 200\nF:\n");
	CHECK_I64(result.status, 0);
	expect_at(&result, 0, reaches, 2);
	expect_at(&result, 2, far_after_reaches, 5);
	CHECK_U64(run_section(&result, ".text")->data.length, 329);
	run_free(&result);

	/* One byte more and the growth takes it to 128: the outer one is long too, and the first check sees it, so two passes settle both. */
	counting = *as_target_ops_for(ZC_ARCH_X86_64);
	counting.instruction = counting_instruction;
	x64_instructions = 0;
	run_with(&result, &counting, ".text\njmp L1\njmp F\n.space 123\nL1:\n.space 200\nF:\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(x64_instructions, 4);
	expect_at(&result, 0, too_far, 5);
	CHECK_U64(run_section(&result, ".text")->data.length, 333);
	run_free(&result);

	/* A jump that begins at the target grows after the label, which stays 127 bytes ahead. */
	run_x64(&result, ".text\njmp L1\n.space 127\nL1:\njmp F\n.space 200\nF:\n");
	CHECK_I64(result.status, 0);
	expect_at(&result, 0, reaches, 2);
	expect_at(&result, 129, at_target, 5);
	CHECK_U64(run_section(&result, ".text")->data.length, 334);
	run_free(&result);
}

/* Checks alignment between a jump and its target, and the sections' own jumps, which do not move one another. */
static void
test_x64_align_and_sections(void)
{
	static const unsigned char kept_long[] = { 0xe9, 0x7e, 0x00, 0x00, 0x00 };
	static const unsigned char near_jump[] = { 0xeb, 0x7d };
	static const unsigned char interleaved[] = { 0xe9, 0x81, 0x00, 0x00, 0x00 };
	struct run result;

	/* With the short form the label would be 129 bytes ahead; long, the padding swallows it and it is 126, but a jump once long stays long. */
	expect_x64(".text\njmp L\n.space 10\n.p2align 4\n.space 115\nL:\n", kept_long, 5, 131);

	/* A long jump of another section does not move the label of this one: 125 bytes ahead stays short. */
	run_x64(&result, ".text\njmp L1\n.section .text.b,\"ax\"\njmp L2\n.space 200\nL2:\n.text\n.space 125\nL1:\n");
	CHECK_I64(result.status, 0);
	expect_head(&result, ".text", near_jump, 2, 127);
	run_free(&result);

	/* The chain of the sections' own jumps still counts when another section's jumps stand between them. */
	run_x64(&result, ".text\njmp L1\n.section .text.b,\"ax\"\njmp L2\nL2:\n.text\n.space 124\njmp L3\nL1:\n.space 200\nL3:\n");
	CHECK_I64(result.status, 0);
	expect_head(&result, ".text", interleaved, 5, 334);
	run_free(&result);
}

/* Checks which x86_64 branches have a short form. */
static void
test_x64_targets(void)
{
	static const unsigned char to_next[] = { 0xeb, 0x00 };
	static const unsigned char global_form[] = { 0xe9 };
	static const unsigned char plt_form[] = { 0xe9 };
	static const unsigned char call_form[] = { 0xe8, 0x00, 0x00, 0x00, 0x00 };
	static const unsigned char loop_form[] = { 0xe2, 0xfe };
	static const unsigned char indirect_form[] = { 0xff, 0xe0 };
	static const unsigned char prefixed_form[] = { 0x2e, 0xe9, 0x00, 0x00, 0x00, 0x00 };

	expect_x64(".text\njmp L\nL:\n", to_next, 2, 2);
	expect_x64(".text\njmp 1f\n1:\n", to_next, 2, 2);

	/* A global label of the same section may be replaced at link time, and an undefined or far one is not known. */
	expect_x64(".text\njmp G\nnop\n.globl G\nG:\n", global_form, 1, 6);
	expect_x64(".text\njmp ext\n", global_form, 1, 5);
	expect_x64(".text\njmp M\n.section .text.b,\"ax\"\nM:\n", global_form, 1, 5);

	/* A modifier keeps the near form, and call, loop, an indirect jump and a prefixed jump have no short form. */
	expect_x64(".text\njmp L@PLT\nL:\n", plt_form, 1, 5);
	expect_x64(".text\ncall L\nL:\n", call_form, 5, 5);
	expect_x64(".text\nL:\nloop L\n", loop_form, 2, 2);
	expect_x64(".text\njmp *%rax\n", indirect_form, 2, 2);
	expect_x64(".text\ncs jmp L\nL:\n", prefixed_form, 6, 6);
}

/* Checks that the 16-bit and 32-bit code of an x86_64 object, the 64-bit code of an i386 object and a text kept near are not shortened. */
static void
test_x64_not_shortened(void)
{
	static const unsigned char near32[] = { 0xe9, 0x00, 0x00, 0x00, 0x00 };
	static const unsigned char wide_push[] = { 0x68, 0x01, 0x00, 0x00, 0x00 };
	static const unsigned char both[] = { 0xe9, 0x00, 0x00, 0x00, 0x00, 0xeb, 0x00 };
	static const unsigned char short_form[] = { 0xeb, 0x00 };
	static const char source[] = ".text\njmp L\nL:\n";
	const struct as_target_ops *ops;
	struct run result;
	int status;

	/* .code32: neither the jump nor an immediate that could be a byte takes its short form. */
	expect_x64(".text\n.code32\njmp L\nL:\n", near32, 5, 5);
	expect_x64(".text\n.code32\npushl $(B - A)\nA:\nnop\nB:\n", wide_push, 5, 6);
	expect_x64(".text\n.code32\njmp A\nA:\n.code64\njmp B\nB:\n", both, 7, 7);

	/* An i386 object shortens its own jumps as before, and its 64-bit code keeps the near form. */
	ops = as_target_ops_for(ZC_ARCH_I386);
	run_with(&result, ops, ".text\njmp L\nL:\n.code64\njmp M\nM:\n");
	CHECK_I64(result.status, 0);
	expect_at(&result, 0, short_form, 2);
	expect_at(&result, 2, near32, 5);
	run_free(&result);

	/* The compiler's text kept near is assembled with every jump near; otherwise it is shortened. */
	result.stream = tmpfile();
	zc_diag_init(&result.diag, "as", result.stream);
	zc_obj_init(&result.obj, &zc_target_x86_64);
	status = as_assemble_compiled("t.s", source, strlen(source), &zc_target_x86_64, NULL, 0, AS_TEXT_NEAR_BRANCHES, &result.obj, &result.diag);
	CHECK_I64(status, 0);
	expect_head(&result, ".text", near32, 5, 5);
	run_free(&result);

	result.stream = tmpfile();
	zc_diag_init(&result.diag, "as", result.stream);
	zc_obj_init(&result.obj, &zc_target_x86_64);
	status = as_assemble_compiled("t.s", source, strlen(source), &zc_target_x86_64, NULL, 0, 0, &result.obj, &result.diag);
	CHECK_I64(status, 0);
	expect_head(&result, ".text", short_form, 2, 2);
	run_free(&result);
}

/* Checks a weak target, which the linker may replace, a label alias and a distance counted from '.'. */
static void
test_x64_target_names(void)
{
	static const unsigned char weak_near[] = { 0xe9, 0x00, 0x00, 0x00, 0x00 };
	static const unsigned char alias_short[] = { 0xeb, 0x01, 0x90 };
	static const unsigned char dot_short[] = { 0xeb, 0x03, 0x90, 0x90, 0x90 };
	static const unsigned char dot_near[] = { 0xe9, 0xc3, 0x00, 0x00, 0x00 };

	expect_x64(".text\n.weak W\njmp W\nW:\n", weak_near, 5, 5);
	expect_x64(".text\n.set x, L\njmp x\nnop\nL:\n", alias_short, 3, 3);

	/* .+5 counts from the start of the jump: three bytes past the end of the short form. */
	expect_x64(".text\njmp .+5\nnop\nnop\nnop\n", dot_short, 5, 5);
	expect_x64(".text\njmp .+200\n", dot_near, 5, 5);
}

/*
 * Checks the distances .if and .rept take: between two labels with nothing
 * whose length the layout decides between them it is a constant, and else it
 * is refused.
 */
static void
test_x64_distances(void)
{
	static const unsigned char repeated[] = { 0x90, 0x90, 0x90, 0x90, 0xf4 };
	static const unsigned char kept16[] = { 0x40, 0xf4 };
	static const unsigned char other_section[] = { 0x90, 0xf4 };
	static const unsigned char equated[] = { 0x90, 0x90, 0xf4 };
	static const unsigned char common[] = { 0xf4 };
	static const char *const refused[] = {
		/* A jump that may be shortened, forward or conditional. */
		".text\na:\njmp c\nc:\nb:\n.if b - a\n.endif\n",
		".text\na:\njne c\nc:\nb:\n.rept b - a\n.endr\n",
		/* An alignment, in bytes too, and .org. */
		".text\na:\nnop\n.p2align 2\nb:\n.if b - a\n.endif\n",
		".text\na:\nnop\n.balign 8\nb:\n.if b - a\n.endif\n",
		".text\na:\n.org 8\nb:\n.if b - a\n.endif\n",
		/* A space, an immediate and a displacement whose size a varying distance gives. */
		".text\na:\njmp c\nc:\ns:\n.skip c - a\nt:\n.if t - s\n.endif\n",
		".text\na:\njmp c\nc:\ns:\naddq $(c - a), %rax\nt:\n.if t - s\n.endif\n",
		".text\na:\njmp c\nc:\ns:\nmovq %rax, (c - a)(%rsp)\nt:\n.if t - s\n.endif\n",
		".text\na:\njmp c\nc:\n.set n, c - a\ns:\naddq $n, %rax\nt:\n.if t - s\n.endif\n",
		/* The varying distance itself, through .set and arithmetic. */
		".text\na:\njmp c\nc:\n.set n, c - a\n.if n\n.endif\n",
		".text\na:\njmp c\nc:\n.if -(c - a)\n.endif\n",
		".text\na:\njmp c\nc:\n.if (c - a) + 1\n.endif\n"
	};
	struct run result;
	size_t index;

	/* Only fixed instructions between the labels: two bytes, so two more nops and a hlt. */
	expect_x64(".text\na:\nnop\nnop\nb:\n.rept b - a\nnop\n.endr\n.if b - a == 4\n.error \"four\"\n.endif\n.if b - a == 2\nhlt\n.endif\n", repeated, 5, 5);

	/* The 32-bit code of an x86_64 object has one length; incl is one byte there. */
	expect_x64(".text\n.code32\na:\nincl %eax\nb:\n.code64\n.if b - a == 1\nhlt\n.endif\n", kept16, 2, 2);

	/* What another section holds does not count. */
	expect_x64(".text\na:\nnop\n.section .text.b,\"ax\"\njmp q\nq:\n.p2align 4\n.text\nb:\n.if b - a == 1\nhlt\n.endif\n", other_section, 2, 2);

	/* A name set to a fixed distance is that distance. */
	expect_x64(".text\na:\nnop\nnop\nb:\n.set d, b - a\n.if d == 2\nhlt\n.endif\n", equated, 3, 3);

	/* A local common symbol is a label of .bss after the alignment before it. */
	expect_x64(".bss\n.balign 4\na:\n.local x\n.comm x, 4\n.text\n.if x - a == 0\nhlt\n.endif\n", common, 1, 1);

	for (index = 0; index < ZC_COUNTOF(refused); index++) {
		run_x64(&result, refused[index]);
		CHECK(result.status != 0);
		CHECK_I64(run_said_times(&result, "must be a constant known before the layout"), 1);
		run_free(&result);
	}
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
	test_x64_edges();
	test_x64_chain();
	test_x64_stretched_edges();
	test_x64_align_and_sections();
	test_x64_targets();
	test_x64_not_shortened();
	test_x64_target_names();
	test_x64_distances();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_relax");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
